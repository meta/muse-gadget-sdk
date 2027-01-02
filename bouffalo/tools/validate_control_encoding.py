#!/usr/bin/env python3
"""Exercise the actual control encoder and command schema with a native build.

Verify wire equivalence, encoding without heap allocations, and rejection of
oversized records. No hardware resets or Muse credentials are required.
"""
import argparse
import json
import re
import subprocess
import tempfile
from pathlib import Path


from project_paths import ROOT,BOUFFALO_SDK_ROOT


def extract(path, name):
    source = path.read_text()
    definition = re.search(
        r"(?m)^[^\n;{}]*\b" + re.escape(name) + r"\([^;{}]*\)\s*\{",
        source,
    )
    if not definition:
        raise ValueError(f"Function {name} not found in {path}")
    brace = definition.end() - 1
    tokens = r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|\x27(?:\\.|[^\x27\\])*\x27|[{}]'
    depth = 0
    for token in re.finditer(tokens, source[brace:]):
        if token[0] == "{":
            depth += 1
        elif token[0] == "}":
            depth -= 1
            if depth == 0:
                return source[definition.start():brace + token.end()]
    raise ValueError(f"Unclosed function {name} in {path}")


def main(args):
    cjson = Path(args.sdk_root) / "components/utils/cjson"
    noise = ROOT / "port/muse_noise.cpp"
    noise_source = noise.read_text()
    capacity = re.search(r"\bcontrol\[([^]]+)\]", noise_source)
    if not capacity:
        raise ValueError("Production control buffer definition not found")
    schema = ROOT / "components/muse/muse_media_commands.c"
    functions = [
        extract(ROOT / "port/muse_commands.c", "add_empty_command"),
        extract(ROOT / "port/muse_commands.c", "muse_commands_schema"),
        extract(schema, "add_command"),
        extract(schema, "muse_display_register_commands"),
        extract(schema, "advertise"),
        extract(schema, "muse_audio_register_commands"),
    ]
    if args.profile == "core":
        functions.append("static void muse_media_register(cJSON *) {}")
    else:
        functions.append(extract(ROOT / "components/muse/muse_media.c", "muse_media_register"))
    if args.home_link:
        functions.append(extract(ROOT / "port/muse_discovery.c", "muse_discovery_register"))
    functions += [extract(noise, "encode_control"), extract(noise, "registration")]
    source = r'''
#include "cJSON.h"
#include "muse_target.h"
#ifndef MUSE_SCREEN_WIDTH
#define MUSE_SCREEN_WIDTH 1024
#define MUSE_SCREEN_HEIGHT 600
#endif
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
static bool allow_allocations=true;
static bool muse_display_ready(){return true;}
static size_t allocation_calls;
static const char *muse_node_id="gadget-000001",*muse_device_name="MuseGadget-000001";
#include "muse_control_records.hpp"
struct Workspace { uint8_t control[@CAPACITY@]; uint32_t canary=0x1234abcd; };
static void *tracked_malloc(size_t n){allocation_calls++;return allow_allocations?malloc(n):nullptr;}
''' + "\n".join(functions) + r'''
int main(){
    cJSON_Hooks hooks{tracked_malloc,free};cJSON_InitHooks(&hooks);
    // Multiple records can share one chunk, including after a split header.
    MuseControlRecords records;
    std::string wire;
    for (const auto &payload : {std::string(6000, 'a'), std::string(4000, 'b')}) {
        for (unsigned i = 0; i < 4; ++i)
            wire.push_back((payload.size() >> (8 * i)) & 255);
        wire += payload;
    }
    unsigned seen = 0;
    auto receive = [&](const uint8_t *bytes, size_t size) {
        if (seen++ == 0)
            assert(std::string((const char *)bytes, size) == std::string(6000, 'a'));
        else
            assert(std::string((const char *)bytes, size) == std::string(4000, 'b'));
        return true;
    };
    const auto *data = (const uint8_t *)wire.data();
    assert(records.feed(data, 2, receive) && seen == 0);
    assert(records.feed(data + 2, 15, receive) && seen == 0);
    assert(records.feed(data + 17, wire.size() - 17, receive) && seen == 2);
    const uint8_t too_large[] = {0, 32, 0, 0};
    assert(!records.feed(too_large, sizeof(too_large), receive) && seen == 2);
    cJSON *message=registration();assert(message);
    cJSON *params=cJSON_GetObjectItemCaseSensitive(message,"params");
    cJSON *commands=cJSON_GetObjectItemCaseSensitive(params,"commands_v2");
    for (const char *name : {"voice.record", "voice.start", "voice.end", "voice.configure_tts"})
        assert(!cJSON_GetObjectItemCaseSensitive(commands, name));
    assert(cJSON_IsObject(cJSON_GetObjectItemCaseSensitive(commands,"device.guide")));
    /* protocols/DEVICE.md identity rules. */
    assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(params,"device_family")),"gadget"));
    const char *model_id=cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(params,"model_id"));
    assert(model_id && *model_id && strlen(model_id)<=64 && strspn(model_id,"abcdefghijklmnopqrstuvwxyz0123456789-")==strlen(model_id));
    assert(strncmp(model_id,"muse-",5) && strncmp(model_id,"esp-link",8));
    const char *model_name=cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(params,"metadata"),"model_name"));
    assert(model_name && *model_name && strlen(model_name)<=128 && !strpbrk(model_name,"\"\\\\"));
    for(const char *p=model_name;*p;p++)assert(*p>=0x20 && *p<=0x7e);
#ifdef CONFIG_MUSE_HOME_LINK
    assert(cJSON_GetObjectItemCaseSensitive(commands,"device.discover"));
#else
    assert(!cJSON_GetObjectItemCaseSensitive(commands,"device.discover"));
#endif
    const bool discover_advertised=cJSON_GetObjectItemCaseSensitive(commands,"device.discover")!=nullptr;
    size_t before=allocation_calls;char *reference=cJSON_PrintUnformatted(message);assert(reference);
    size_t allocating_print_calls=allocation_calls-before;
    size_t expected_size=strlen(reference),command_count=cJSON_GetArraySize(commands);
    assert(expected_size<=kControlJsonMax);
    Workspace workspace{};size_t record_size=0;
    allow_allocations=false;assert(!cJSON_PrintUnformatted(message));
    before=allocation_calls;
    assert(encode_control(workspace,message,record_size));
    assert(allocation_calls==before && record_size==expected_size+4);
    uint32_t length=0;for(unsigned i=0;i<4;i++)length|=(uint32_t)workspace.control[i]<<(8*i);
    assert(length==expected_size);
    assert(!memcmp(workspace.control+4,reference,expected_size));
    assert(workspace.canary==0x1234abcd);
    free(reference);cJSON_Delete(message);
    allow_allocations=true;
    std::string large(9000,'x');cJSON *oversized=cJSON_CreateString(large.c_str());assert(oversized);
    allow_allocations=false;before=allocation_calls;record_size=999;
    assert(!encode_control(workspace,oversized,record_size));
    assert(allocation_calls==before && record_size==0 && workspace.canary==0x1234abcd);
    cJSON_Delete(oversized);
    puts("CONTROL_ENCODER_TEST_PASS");
    printf("{\"result\":\"PASS\",\"registration_bytes\":%zu,\"command_count\":%zu,\"legacy_print_allocations\":%zu,\"fixed_encoder_allocations\":0,\"wire_equivalence\":true,\"oversize_rejected\":true,\"buffer_canary_intact\":true,\"discover_advertised\":%s}\n",expected_size,command_count,allocating_print_calls,discover_advertised?"true":"false");
}
'''
    source = source.replace("@CAPACITY@", capacity[1])
    with tempfile.TemporaryDirectory(prefix="muse-control-") as temp:
        work = Path(temp)
        (work / "control.cpp").write_text(source)
        subprocess.run([
            "cc", "-I" + str(cjson), "-c", str(cjson / "cJSON.c"),
            "-o", str(work / "cjson.o"),
        ], check=True)
        flags = ["-DBL616CL=1", "-DMUSE_SCREEN_WIDTH=480", "-DMUSE_SCREEN_HEIGHT=320"] if args.chip == "bl616cl" else []
        if args.home_link:
            flags.append("-DCONFIG_MUSE_HOME_LINK=1")
        if args.profile == "tts":
            flags.append("-DCONFIG_MUSE_LOCAL_TTS=1")
        subprocess.run([
            "c++", "-std=c++17", *flags, "-I" + str(cjson), "-I" + str(ROOT / "port"),
            str(work / "control.cpp"),
            str(work / "cjson.o"), "-o", str(work / "control"),
        ], check=True)
        completed = subprocess.run([str(work / "control")], check=True, capture_output=True, text=True)
        result = json.loads(completed.stdout.splitlines()[-1])
        result["profile"] = args.profile
        result["chip"] = args.chip
        result["home_link"] = args.home_link
        if args.output:
            path = Path(args.output)
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(json.dumps(result, indent=2) + "\n")
        print(json.dumps(result, indent=2))


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--sdk-root", default=str(BOUFFALO_SDK_ROOT))
    parser.add_argument("--output")
    parser.add_argument("--profile", choices=("core", "media", "tts"), default="core")
    parser.add_argument("--chip", choices=("bl618dg", "bl616cl"), default="bl618dg")
    parser.add_argument("--home-link", action="store_true", help="Include device.discover")
    main(parser.parse_args())
