/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
import Foundation

/* After the gadget ends a stream itself it discards Data until the next change_data_type (mgcommands.h):
 * the other stream's next write must select it first, whatever the app did in between, or the gadget
 * discards that stream for good. selector(for:) is the send loop's choice before each Data write. */
enum DataRouteTests {
    static func check(_ ok: Bool, _ what: String, line: Int = #line) {
        Tests.check(ok, "DataRouteTests: " + what, line: line)
    }

    static let sbc = Data(repeating: 0, count: 60)
    static let selectVideo = Data([Mg.cmdChangeDataType, Mg.typeVideoH264])
    static let audioEnded: [UInt8] = [Mg.cmdStreamAudio, 3, 1]   /* stop_streaming, drop */
    static let audioBusy: [UInt8] = [Mg.cmdError, Mg.cmdStreamAudio, 1, 4, 0]   /* code busy */

    /* A UI stream with Tone beside it, the last Data write the audio's (never started: no Bluetooth). */
    static func playing() -> GadgetLink {
        let g = GadgetLink(listener: GadgetLinkProofTests.Listener())
        g.proofRequired = false
        g.close()
        g.startUiStreaming(w: 240, h: 240, fps: 15, kbps: 400, bands: 1)
        g.startAudio(sbc, frameBytes: 60, lc3: false)
        _ = g.selector(for: Mg.typeSbc)
        return g
    }

    static func run() {
        /* The gadget's own sound takes the speaker: the next UI frame selects the video, once. */
        var g = playing()
        g.onControl(audioEnded)
        check(g.selector(for: Mg.typeVideoH264) == selectVideo, "video after the gadget's end went unselected")
        check(g.selector(for: Mg.typeVideoH264) == nil, "a second change_data_type for the same stream")

        /* Tone again before the next frame (a UI stream can be quiet for seconds), refused busy. */
        g = playing()
        g.onControl(audioEnded)
        g.startAudio(sbc, frameBytes: 60, lc3: false)
        g.onControl(audioBusy)
        check(!g.audioOn() && g.selector(for: Mg.typeVideoH264) == selectVideo,
              "video after a refused audio retry went unselected")

        /* The same retry taken: with the video on the gadget still holds Data, so the frame selects too. */
        g = playing()
        g.onControl(audioEnded)
        g.startAudio(sbc, frameBytes: 60, lc3: false)
        check(g.selector(for: Mg.typeVideoH264) == selectVideo, "video after an audio retry went unselected")

        /* The user's stop crosses the gadget's end: the gadget has nothing to stop and keeps holding Data. */
        g = playing()
        g.stopAudio()
        g.onControl(audioEnded)
        check(g.selector(for: Mg.typeVideoH264) == selectVideo,
              "video after a stop that crossed the gadget's end went unselected")

        /* The gadget ends the video while Data is the video's, and the stream restarts before the next audio
         * write: that write selects the audio. */
        g = playing()
        _ = g.selector(for: Mg.typeVideoH264)
        g.onControl([Mg.cmdStreamVideo, Mg.vStopStreaming, 1])
        g.startUiStreaming(w: 240, h: 240, fps: 15, kbps: 400, bands: 1)
        check(g.selector(for: Mg.typeSbc) == Data([Mg.cmdChangeDataType, Mg.typeSbc]),
              "audio after the gadget ended the video went unselected")
    }
}
