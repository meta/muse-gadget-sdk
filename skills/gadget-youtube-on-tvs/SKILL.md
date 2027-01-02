---
name: gadget-youtube-on-tvs
description: >-
  Play one exact, user-confirmed YouTube video in the TV's own YouTube app through Muse
  Home Link: open the app, get the app's YouTube screen ID (read from the TV, with a
  one-time TV code as backup) and send the video through YouTube's Lounge API. Tested
  on Samsung Tizen and LG webOS TVs; other TVs that run the YouTube app follow the same
  flow through their own device skill, unverified. Covers one-time setup,
  troubleshooting, and an LG deep-link alternative that avoids the Lounge API. Not for
  playlists or queue control.
---

# YouTube on TVs

Use this skill when the user asks to play a specific YouTube video on a TV that runs the
YouTube app and that current discovery has confirmed. It starts that one video in the
TV's installed YouTube app. It was tested on a Samsung Tizen TV and an LG webOS TV. The
flow is the same for every TV and has three parts:

1. **Open the YouTube app.** This is the only brand-specific part.
2. **Get the app's YouTube `screenId`.** Read it from the TV where the TV allows it. As a
   backup, the user links the TV once with a code from the YouTube app.
3. **Send the video** through YouTube's Lounge API, the way a phone casts it.

Do all three on every play request, in this order, starting from the TV's state right
now. In testing, a video sent while YouTube was not open on the TV did not play.

| TV | Open the app | `screenId` | One-time setup |
| --- | --- | --- | --- |
| Samsung Tizen (tested TV) | REST app launch on port 8001 | Read from the TV each time | None |
| LG webOS (tested TV) | Paired SSAP launch | TV code, once; the TV refuses the read | Pairing prompt, then the TV code |
| Another model of either brand | As for its brand | Read if the TV allows it, otherwise the TV code | Unverified; check each step |
| Another brand (untested) | That TV's own device skill, or the user opens YouTube with the remote | Read if the TV allows it, otherwise the TV code | Whatever its own skill needs, then the TV code if the read is refused |

These are community-observed paths, not official integrations. For device identification,
pairing, credentials and TLS trust, follow the TV's own device skill:
[Samsung Tizen TVs](../gadget-samsung-tizen-tvs/SKILL.md),
[LG webOS TVs](../gadget-lg-webos-tvs/SKILL.md), or the matching skill in the
[catalog](../CATALOG.md) for another brand. This skill adds only the YouTube steps.

Parts 2 and 3 talk to the YouTube app and to YouTube, not to the TV's own software, so
they are written once for every TV. They were run on the two tested TVs only. On any
other TV, tell the user before the first attempt that the path is unverified there.

## Identify the Device

- Confirm brand, model and firmware from current discovery and the brand skill's own
  read. Tested on a Samsung `UN65TU7000BXZA` (YouTube app `2.1.513`) and an LG
  `65UN7300AUD` (webOS TV 5.0, release `5.6.2`, YouTube app `1.62.2`); other models and
  firmware can differ.
- Use the exact IPv4 address from the current discovery result. If the address in a
  device's own announcement differs from the address it answers from, or a connection to
  it closes without a response, the TV is probably on a different network from Home
  Link. Stop and say so; do not try other addresses or ports.
- To read the `screenId`, take the TV's DIAL description URL from the discovery entry
  for `urn:dial-multiscreen-org:service:dial:1`. Its response carries an
  `Application-URL` header; add a trailing slash if it has none. Read it each time and
  do not hard-code it. Use the description URL and the `Application-URL` only if each is
  `http://<tv-ip>[:<port>]/<path>` with the confirmed IPv4 address as the host and no
  user name, password, query or fragment: only the port and path may differ. Otherwise
  stop and report it. Tested values: Samsung `http://<tv-ip>:7678/nservice/` giving
  `http://<tv-ip>:8080/ws/app/` (singular `app`); LG `http://<tv-ip>:1574/` giving
  `http://<tv-ip>:36866/apps`.

## Prerequisites

Read and follow the Home Link networking and safety rules in `~/docs/devices/home_link.md`.

- Home Link online and stable. If its health shows it reconnecting repeatedly, stop
  before sending anything to the TV.
- TV requests go through Home Link only. The YouTube requests in this skill (the video
  lookup and the Lounge API) are internet requests to `www.youtube.com` and use the
  normal internet path. Never send a TV request over normal egress as a fallback.
- Send TV requests only to the confirmed `<tv-ip>`, and YouTube requests only to
  `https://www.youtube.com` with certificate checks on. Follow no redirects on any of
  them, including in clients that follow them by default such as Python `requests`: a
  `3xx` is a failure, so stop and report it, and never request its `Location`.
- LG: the pairing and stored client key from the LG skill, and an SSAP client that can
  reach `wss://<tv-ip>:3001` through Home Link's HTTP `CONNECT` proxy. On the tested set,
  port 3000 was open but did not serve a WebSocket.
- Samsung: no pairing is needed for this flow.
- Another brand: whatever its own device skill requires to launch an app and, where it
  can, to read the foreground app.
- Treat a `screenId`, a TV code and the Lounge token as credentials for the TV's YouTube
  session: keep them out of logs and command arguments, and do not repeat them in chat.
  A `screenId` read from the TV is read fresh each time and not stored. A `screenId`
  obtained from a TV code goes in the runtime's private credential storage, as for the
  SSAP client key.
- Permission to interrupt what is on screen. Playing a video brings YouTube to the
  foreground and replaces the TV's current YouTube queue.

## One-Time Setup

Some TVs need a person at the TV once before Muse can play videos on its own. Before a
first play, check what is already in place and ask for only what is missing, one step at
a time. Say what the step is for and what the user will see on the TV.

| TV | One-time steps |
| --- | --- |
| A TV that allows the YouTube status read (the tested Samsung) | None |
| LG webOS | Pair Muse with the TV, then link the TV's YouTube app |
| Any other TV whose YouTube status read returns `403`, or that has no DIAL entry in discovery | Link the TV's YouTube app |

**Pair Muse with the TV (LG).** Needed when no client key is stored for this TV. Tell the
user a connection prompt will appear on the TV and that they accept it with the remote.
Send the pairing request only once they say they are at the TV. "Open the YouTube App"
has the details.

**Link the TV's YouTube app.** This is the backup for a TV that does not let its
`screenId` be read. It is needed when no `screenId` is stored for that TV. Ask the user
to:

1. Open YouTube on the TV, choosing a profile if it asks.
2. Open Settings in the YouTube app and choose "Link with TV code".
3. Read out the code on screen. On the tested TV it was 12 digits in groups of three.

Then send `GET https://www.youtube.com/api/lounge/pairing/get_screen?pairing_code=<digits>`
with the digits only. A `200` returns JSON carrying the `screenId`: store it as described
in Prerequisites and tell the user the TV is linked. Exchange the code straight away. A
code that had worked returned `404` when sent again nine minutes later, and so did a
made-up code.

After setup, the tested LG played videos with nobody at the TV. Repeat a step only when
Troubleshooting points to it.

## Choose and Verify the Video

1. Play only a video the user identified exactly: a YouTube URL or an 11-character video
   ID. If they gave a title or description, search, show exactly one candidate with its
   title and channel, and play it only after a clear yes. Never play the first or closest
   result on your own.
2. Verify every ID before any TV request, including one the user supplied:
   `GET https://www.youtube.com/oembed?format=json&url=https://www.youtube.com/watch?v=<video-id>`.
   A `200` returns `title` and `author_name`. If the lookup fails, play nothing. The
   lookup confirms title and channel only; it says nothing about suitability for the
   room.
3. One video per request. Do not send playlists, extra queue items or autoplay chains.

## Open the YouTube App

Do this first on every play request, including a second request in the same chat.
Do not rely on what an earlier request or an earlier step found: the user may have closed
YouTube with the remote since then. The order is always:

1. Ask the TV which app is in the foreground now.
2. If it is not YouTube, launch YouTube once and wait.
3. Ask the TV again and confirm YouTube is in the foreground. If it is not, stop and tell
   the user. Do not send the video.

Only the TV, or a person looking at it, can answer this. YouTube's side cannot: with the
tested LG showing live TV, a Lounge session still listed the TV and reported a queued
video. Ask the user instead of the TV only when the TV's own device skill has no
reliable foreground-app read (see "Another brand" below). Samsung and LG report it, so
always ask the TV there.

**Samsung Tizen**

1. Check whether the app is in the foreground:
   `GET http://<tv-ip>:8001/api/v2/applications/<youtube-app-id>` reports `running` and
   `visible`. Use `visible`: `running: true` alone can be an app in the background.
2. If `visible` is not `true`, send a bodyless `POST` to that same `:8001` path. Resolve
   the app ID against the TV: the `GET` returns the app's `name`. On the tested TV
   `111299001912` was YouTube (`200`, body `true`) and `9Ur5IzDKqV.YouTube` returned
   `404`.
3. Read the same `GET` again and confirm `visible: true` before going on. On the tested TV
   it changed from `false` to `true` after the launch.
4. Do not use these on Samsung; each failed on the tested TV:
   - DIAL launch: `POST <Application-URL>YouTube` returned `403` with an empty body, both
     with `v=<video-id>` and with an empty body. See Limits.
   - Paired WebSocket `ed.apps.launch` for YouTube, as `DEEP_LINK` with the video ID or
     as `NATIVE_LAUNCH`: it was authorized but did not open the app or change the video.

**LG webOS**

1. Connect and register as the LG skill describes. For a client without a stored key the
   TV answers `pairingType: PROMPT` with `returnValue: true` and sends `registered` only
   after someone accepts the on-screen prompt. An unanswered prompt does not fail, it
   just waits. Ask the user to be at the TV before a first pairing, use a finite
   timeout, and do not send repeated pairing requests. With the stored key the TV
   registers the client without a prompt.
2. Read `ssap://com.webos.applicationManager/getForegroundAppInfo` and confirm
   `youtube.leanback.v4` is in the TV's installed-app list. Use the ID the TV returns.
   With live TV on screen the tested set reported `com.webos.app.livetv`.
3. If the foreground app is not YouTube, send one `ssap://system.launcher/launch` with
   payload `{"id": "youtube.leanback.v4"}` and no `params`, then wait. The tested wait
   was 20 seconds; a shorter wait was not tried. Do not put the video ID in this launch:
   see "LG Deep-Link Alternative" for what that does.
4. Read `getForegroundAppInfo` again and confirm it now reports `youtube.leanback.v4`
   before going on.

**Another brand (untested)**

1. Use that TV's own device skill to read the foreground app and to launch YouTube,
   resolving the YouTube app ID against the TV as that skill describes.
2. If that skill cannot launch apps, or the TV has no skill, ask the user to open
   YouTube with the remote.
3. If that skill has no reliable foreground-app read, ask the user whether YouTube is
   open on the TV: their answer takes the place of the TV's in steps 1 and 3 above.
   Send the video only after a clear yes, and ask again afterwards (see "Verify the
   Result").
4. Do not launch YouTube over DIAL. See Limits.

## Get the Screen ID

1. **Read it from the TV.** `GET <Application-URL>YouTube`, with the `Application-URL`
   checked as in "Identify the Device". On a TV that allows the read,
   the XML reports `<state>`, and once the app is running it also carries
   `<additionalData>` with a `<screenId>`. With the app stopped the state is `stopped`
   and there is no `screenId`. After a launch, re-read every 5 seconds for up to 60
   seconds: on the tested Samsung the state became `running` first and the `screenId`
   appeared about 15 seconds after the launch.
2. **Backup: the stored `screenId` from a TV code.** If the read returns `403`, the TV
   does not expose the `screenId`. The tested LG did this, with an empty body. Use the
   `screenId` stored for this TV, or do the link step in One-Time Setup if there is none.
   Once a TV has refused the read, do not keep trying it on later requests.

If discovery shows no DIAL entry for the TV, go straight to the backup.

The backup was tested on the LG only. On a Samsung that refuses the read, or on another
brand, open the app as above and use the stored `screenId`; those combinations were not
tested.

## Send the Video

Send nothing here until the TV itself has just reported YouTube in the foreground
("Open the YouTube App"). The one exception is a TV whose device skill has no reliable
foreground-app read: there, the user's clear yes just now that YouTube is open on the TV
takes its place. Never use it on Samsung or LG. In one run through Home Link the video
was sent while the TV was on live TV, and it did not play.

Every request here is a `POST` with headers `Origin: https://www.youtube.com/` and
`Content-Type: application/x-www-form-urlencoded`, and its fields form-encoded in the body.

1. Get a Lounge token: `POST https://www.youtube.com/api/lounge/pairing/get_lounge_token_batch`
   with form field `screen_ids=<screenId>`. The JSON carries `screens[0].loungeToken`.
2. Open a session: `POST https://www.youtube.com/api/lounge/bc/bind?RID=0&VER=8&CVER=1` with
   the extra header `X-YouTube-LoungeId-Token: <loungeToken>` and the client form fields
   `device=REMOTE_CONTROL`, `id=aaaaaaaaaaaaaaaaaaaaaaaaaa` (26 `a`s), `name=Python`,
   `mdx-version=3`, `pairing_type=cast` and `app=android-phone-13.14.55`. The response is
   not one JSON document; its text contains the session IDs as `["c","<SID>",...]` and
   `["S","<gsessionid>"]`.
3. Check that the `screenId` is a real one. The same response carries a `loungeStatus`
   event listing the session's devices. With a real `screenId` the TV was listed as a
   `LOUNGE_SCREEN` device. With a made-up `screenId` the token and session requests still
   returned `200` and only the remote was listed. If no `LOUNGE_SCREEN` device is listed,
   do not send the playback request: see Troubleshooting. This check does not show that
   YouTube is open: the TV was also listed while it was showing live TV.
4. Send the one playback request:
   `POST https://www.youtube.com/api/lounge/bc/bind?SID=<SID>&gsessionid=<gsessionid>&RID=1&VER=8&CVER=1`
   with the same token header and only these form fields, not the client fields:
   `count=1`, `req0__sc=setPlaylist`, `req0_videoId=<video-id>`, `req0_currentTime=0`,
   `req0_currentIndex=-1`, an empty `req0_listId` and `req0_audioOnly=false`.
5. Send it exactly once. Direct from a laptop it returned `200` at once; from the Muse
   runtime it once returned nothing within 30 seconds and the video still started. A
   missing response means the outcome is unknown: check the result, never resend.

On the tested LG a video sent this way played with nobody touching the remote, both when
no profile screen was showing and when YouTube's profile screen was already on display.

These headers and client fields are the tested values, copied unchanged from casttube
0.2.1's `HEADERS` and `BIND_DATA` (see Sources). Whether the Lounge API accepts other
client identification was not tested. Send the `Origin` header only to
`www.youtube.com`, never to the TV (see Limits).

## LG Deep-Link Alternative

Use this on an LG when the TV has not been linked, or the user does not want the Lounge
API used. It needs only the LG pairing, but it can stop at YouTube's profile screen.

1. Register and check the foreground app as in "Open the YouTube App".
2. Send one `ssap://system.launcher/launch` with payload
   `{"id": "youtube.leanback.v4", "params": {"contentTarget": "v=<video-id>"}}`.
   The tested TV answered `returnValue: true` and YouTube came to the foreground. The
   app's own record (`com.webos.applicationManager/getAppInfo`) declares
   `deeplinkingParams` as `{"contentTarget":"$CONTENTID"}`: one slot for the content ID
   and none for a profile or account.
3. YouTube may open on its profile screen, and on the tested TV this launch raised it
   where a plain launch in the same conditions did not. The screen stays until someone
   picks a profile; waiting did not select one. Tell the user to pick: the requested
   video started on its own once they did. Do not send remote keys to choose a profile
   unless the user asks for a specific one and confirms what is highlighted.
4. Launching while YouTube is already in the foreground was not tested. The app declares
   `handlesRelaunch: false`, and a third-party report for webOS 4.10 says such a launch
   is ignored until the app is closed. If YouTube is already in front, say so and ask
   before closing it.

## Verify the Result

- An accepted request is not playback. `200`, `returnValue: true`, DIAL `running`,
  Samsung `visible: true` and an LG foreground app of `youtube.leanback.v4` only show
  that YouTube is open.
- After a Lounge request, a fresh session ("Send the Video", step 2 again) reports a
  `playlistModified` event whose `videoId` is the queued video. No `nowPlaying` event
  was seen in testing, so this confirms the queue, not the picture. A queued video was
  also reported while the TV was showing live TV.
- Ask the TV again which app is in the foreground. If it is not YouTube, the video is
  not on screen whatever the queue says: see Troubleshooting. On a TV with no reliable
  foreground-app read, the user's answer to the next check stands in for this one.
- Ask the user to confirm the title on screen before reporting success, and report
  the verified title and channel, not just the ID.
- After any uncertain response, read state and ask the user. Do not repeat the playback
  request or the launch.

## Troubleshooting

Work out which step is missing before asking the user for anything, and ask for one
thing at a time. Do not resend a launch or the playback request while diagnosing.

| What you see | Likely cause | What to do |
| --- | --- | --- |
| A connection to the TV closes without a response or times out | TV off, or on a different network from Home Link | Ask the user to check the TV is on and on the same network, then run discovery again. Do not try other addresses |
| LG: no stored client key | Pairing not done | Do the pairing step in One-Time Setup |
| LG: the TV answers the pairing request with `pairingType: PROMPT` and then nothing | The prompt is waiting on the TV and nobody accepted it | Ask the user to go to the TV and say when they are ready, then send one new request. In testing two unanswered requests left nothing stored and the next one was accepted normally |
| The YouTube status read returns `403` and no `screenId` is stored | Link step not done | Do the link step in One-Time Setup |
| `get_screen` returns `404` | Code mistyped, already used or expired | Ask the user to open "Link with TV code" again and read the code now showing |
| The status read works and says `running`, but has no `screenId` | App still starting | Keep polling for up to 60 seconds after the launch. Do not launch again |
| Token and session requests return `200` but no `LOUNGE_SCREEN` device is listed | The `screenId` is not this TV's: a made-up one behaved this way, and a stored one may have gone stale | Redo the link step in One-Time Setup. This recovery was not tested on a TV |
| The queue names the video but another app is in the foreground | YouTube was not open when the video was sent, or the video played and someone has since switched apps | Tell the user what the TV shows and that the video is not on screen. Do not reopen YouTube or send the video again: play it again only when the user asks, as a new play request starting at "Open the YouTube App" |
| The playback request gets no response | Unknown outcome | Do not resend. Open a new session, read the queue and ask the user what is on screen |
| The queue names the video, YouTube is in the foreground, but the user says it is not playing | YouTube is waiting on a screen of its own, such as the profile screen | Ask the user what the TV shows. In testing a video sent this way played through the profile screen; if it does not, ask them to pick a profile |
| The LG deep-link alternative stops at the profile screen | Expected on that route | Ask the user to pick a profile, or link the TV and use the main flow next time |
| Home Link keeps reconnecting | Unstable connection at the Link | Stop and tell the user. Do not send TV requests until it is stable |

## Limits

- Tested on one TV per brand, with one or two videos and one or two runs per path. Treat
  other models, firmware and YouTube app versions as unverified until checked. The LG
  runs of the main flow came soon after a profile had been chosen by hand, not after the
  TV had been off for a long time. Most ran direct from a laptop; one went through Home
  Link.
- The main flow depends on YouTube's Lounge API, which is undocumented and can change or
  stop working without notice. A Lounge request leaves a remote-control client listed on
  the TV's YouTube session and replaces the current queue. How long a `screenId` from a
  TV code stays valid, and which YouTube account a video sent this way plays under, were
  not established. The LG deep-link alternative does not use the Lounge API.
- A `403` from a TV's DIAL server is final. The tested Samsung refused the YouTube launch
  and the tested LG refused even the status read. Those requests carried no `Origin`
  header, which YouTube's DIAL requirement says must be rejected (see Sources). Do not
  add a YouTube `Origin` header or otherwise present as another client to get past it;
  use the TV code backup or report that the TV is not supported.
- No playlists, queue editing, pause, seek, search on the TV, account or profile
  selection, age or content filtering, or power-on.
- Only the Samsung and LG paths were run on a TV. For another brand the flow is
  unverified end to end, and its app launch and foreground check depend on what that
  TV's own device skill can do.
- Prefer a TV's native route where one exists: [Google Cast](../gadget-google-cast/SKILL.md)
  for Cast receivers. The [Roku skill](../gadget-roku-tvs-and-players/SKILL.md) documents
  its own deep-link launch, which was not checked for YouTube.

## Sources

- [casttube `YouTubeSession.py`](https://github.com/ur1katz/casttube/blob/56c1e02963415b965258b59fa526db610443ab8a/casttube/YouTubeSession.py) — `HEADERS`, `BIND_DATA` and the Lounge token, bind and `setPlaylist` requests in "Send the Video" (version 0.2.1).
- [ha-samsungtv-smart `samsungcast.py`](https://github.com/ollo69/ha-samsungtv-smart/blob/0fd29c456effd9619794b01a441e2fac4c6e7999/custom_components/samsungtv_smart/api/samsungcast.py) — reads `screenId` from `:8080/ws/app/YouTube` on Samsung TVs and hands it to casttube.
- [ytcast](https://github.com/MarcoLucidi01/ytcast/tree/2c04a4a46a2673c7e94ad4d1b22d9ccd5e72a93c) — how DIAL's `screenId` bridges to the Lounge API, and `pairing/get_screen` with a TV code when DIAL is unavailable; its DIAL requests send a YouTube `Origin` header.
- [RDK xdialserver `gdial-rest.c`](https://github.com/rdkcentral/xdialserver/blob/652d90d18e5623a2e4f35a4bd34e9a91f71d7bed/server/gdial-rest.c) — quotes the YouTube DIAL requirement that requests without an `Origin` header are rejected.
- [samsung-tv-ws-api](https://github.com/xchwarze/samsung-tv-ws-api/tree/bfc09693919ec9ca13a49282b19c86607a7f1dfa) — Samsung REST application endpoints on port 8001 (version 3.0.7).
- [home-assistant-lg-youtube](https://github.com/kiwaili/home-assistant-lg-youtube/tree/4d593d6cc50ceeaac97a7e33822032fd0852d074) — the `contentTarget` launch on webOS 4.10 and the already-open behavior.
- [bscpylgtv SSAP client](https://github.com/chros73/bscpylgtv/tree/191e8957a164a7a15b0b687071b534394a161aed) — registration, `getForegroundAppInfo` and `system.launcher/launch` with params.
- [oEmbed](https://oembed.com/) — the lookup format; YouTube's endpoint is `https://www.youtube.com/oembed`.
