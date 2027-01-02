---
name: gadget-youtube-on-tvs
description: >-
  Play one exact, user-confirmed YouTube video in the TV's own YouTube app through Muse
  Home Link. Covers Samsung Tizen TVs (DIAL screen ID plus YouTube's Lounge API) and LG
  webOS TVs (paired SSAP launch, then the same Lounge request or a launch carrying the
  video ID). Not for Cast receivers, Roku or other brands, and not for playlists or
  queue control.
---

# YouTube on Samsung and LG TVs

Use this skill when the user asks to play a specific YouTube video on a Samsung Tizen or
LG webOS TV that current discovery has confirmed. It starts that one video in the TV's
installed YouTube app. The two brands need different routes, and both are
community-observed, not official integrations.

| TV | Route | Needs a person at the TV |
| --- | --- | --- |
| Samsung Tizen | Launch the app, read the YouTube app's `screenId` from the TV's DIAL status, then one YouTube Lounge API request over the internet | No |
| LG webOS, cast route | Plain paired SSAP app launch, then one Lounge API request using a `screenId` obtained once from YouTube's "Link with TV code" | First pairing prompt and the one-time TV code |
| LG webOS, deep-link route | One paired SSAP app launch that carries the video ID | First pairing prompt, then YouTube's profile screen each time it appears |

For device identification, pairing, credentials and TLS trust, follow
[Samsung Tizen TVs](../gadget-samsung-tizen-tvs/SKILL.md) or
[LG webOS TVs](../gadget-lg-webos-tvs/SKILL.md). This skill adds only the YouTube steps.

## Identify the Device

- Confirm brand, model and firmware from current discovery and the brand skill's own
  read. Tested on a Samsung `UN65TU7000BXZA` (YouTube app `2.1.513`) and an LG
  `65UN7300AUD` (webOS TV 5.0, release `5.6.2`); other models and firmware can differ.
- Use the exact IPv4 address from the current discovery result. If the address in a
  device's own announcement differs from the address it answers from, or a connection to
  it closes without a response, the TV is probably on a different network from Home
  Link. Stop and say so; do not try other addresses or ports.
- For Samsung, take the DIAL description URL from the discovery entry for
  `urn:dial-multiscreen-org:service:dial:1` (tested: `http://<tv-ip>:7678/nservice/`).
  Its response carries an `Application-URL` header (tested: `http://<tv-ip>:8080/ws/app/`,
  singular `app`). Read it each time; do not hard-code it.

## Prerequisites

Read and follow the Home Link networking and safety rules in `~/docs/devices/home_link.md`.

- Home Link online and stable. If its health shows it reconnecting repeatedly, stop
  before sending anything to the TV.
- TV requests go through Home Link only. The YouTube requests in this skill (the video
  lookup and the Lounge API) are internet requests to `www.youtube.com` and use the
  normal internet path. Never send a TV request over normal egress as a fallback.
- LG: the pairing and stored client key from the LG skill, and an SSAP client that can
  reach `wss://<tv-ip>:3001` through Home Link's HTTP `CONNECT` proxy. On the tested set,
  port 3000 was open but did not serve a WebSocket.
- Samsung: no pairing is needed for this route.
- Treat a `screenId`, a TV code and the Lounge token as credentials for the TV's YouTube
  session: keep them out of chat, logs and command arguments. On Samsung, read the
  `screenId` fresh each time and do not store it. On LG, keep the `screenId` from the TV
  code in the runtime's private credential storage, as for the SSAP client key.
- Permission to interrupt what is on screen. Playing a video brings YouTube to the
  foreground, and the Lounge request replaces the TV's current YouTube queue.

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

## Samsung Tizen Route

1. Read `GET <Application-URL>YouTube`. The XML reports `<state>`; once the app is
   running it also carries `<additionalData>` with a `<screenId>`. With the app stopped
   the state is `stopped` and there is no `screenId`.
2. If there is no `screenId`, launch the app once with a bodyless
   `POST http://<tv-ip>:8001/api/v2/applications/<youtube-app-id>`. Resolve the ID against
   the TV: a `GET` on the same path returns the app's `name`. On the tested TV
   `111299001912` was YouTube (`200`, body `true`) and `9Ur5IzDKqV.YouTube` returned `404`.
   Then re-read the status every 5 seconds for up to 60 seconds. The state became
   `running` first and the `screenId` appeared about 15 seconds after the launch.
3. Get a Lounge token: `POST https://www.youtube.com/api/lounge/pairing/get_lounge_token_batch`
   with form field `screen_ids=<screenId>`. The JSON carries `screens[0].loungeToken`.
4. Open a session: `POST https://www.youtube.com/api/lounge/bc/bind?RID=0&VER=8&CVER=1` with
   header `X-YouTube-LoungeId-Token: <loungeToken>` and the client form fields (`device`,
   `id`, `name`, `mdx-version`, `pairing_type`, `app`). The response text contains the
   session IDs as `["c","<SID>",...]` and `["S","<gsessionid>"]`.
5. Send the one playback request:
   `POST https://www.youtube.com/api/lounge/bc/bind?SID=<SID>&gsessionid=<gsessionid>&RID=1&VER=8&CVER=1`
   with the same token header and form fields `count=1`, `req0__sc=setPlaylist`,
   `req0_videoId=<video-id>`, `req0_currentTime=0`, `req0_currentIndex=-1`, an empty
   `req0_listId` and `req0_audioOnly=false`.
6. Send step 5 exactly once. Direct from a laptop it returned `200` at once; from the Muse
   runtime it returned nothing within 30 seconds and the video still started. A missing
   response means the outcome is unknown: check the result, never resend.

The tested requests in steps 3 to 5 copied casttube 0.2.1's headers and client form
fields unchanged (`HEADERS` and `BIND_DATA` in its `YouTubeSession.py`, see Sources).
Whether the Lounge API accepts other client identification was not tested.

Do not use these paths on Samsung; each failed on the tested TV:

- DIAL launch: `POST <Application-URL>YouTube` returned `403` with an empty body, both
  with `v=<video-id>` and with an empty body. See Limits.
- Paired WebSocket `ed.apps.launch` for YouTube, as `DEEP_LINK` with the video ID or as
  `NATIVE_LAUNCH`: it was authorized but did not open the app or change the video.

## LG webOS Route

1. Connect and register as the LG skill describes. For a client without a stored key the
   TV answers `pairingType: PROMPT` with `returnValue: true` and sends `registered` only
   after someone accepts the on-screen prompt. An unanswered prompt does not fail, it
   just waits. Ask the user to be at the TV before a first pairing, use a finite
   timeout, and do not send repeated pairing requests. With the stored key the TV
   registers the client without a prompt.
2. Read `ssap://com.webos.applicationManager/getForegroundAppInfo` and confirm
   `youtube.leanback.v4` is in the TV's installed-app list. Use the ID the TV returns.

Then use one of two routes. Prefer the cast route when the user has linked the TV once:
it does not stop at YouTube's profile screen.

### Cast route

3. One-time setup, with the user at the TV: in the TV's YouTube app open Settings and
   choose "Link with TV code". Ask the user for the code shown, then send
   `GET https://www.youtube.com/api/lounge/pairing/get_screen?pairing_code=<digits>`.
   A `200` returns JSON carrying the `screenId`. Store it as described in Prerequisites.
4. If YouTube is not in the foreground, send one `ssap://system.launcher/launch` with
   payload `{"id": "youtube.leanback.v4"}` and no `params`, then wait. The tested wait
   was 20 seconds; a shorter wait was not tried.
5. Continue with steps 3 to 6 of the Samsung route, using the stored `screenId`.

On the tested TV a video sent this way played with nobody touching the remote, both
when no profile screen was showing and when the profile screen was already on display.

### Deep-link route

Use this when the TV has not been linked, or the user does not want the Lounge API used.

3. Send one `ssap://system.launcher/launch` with payload
   `{"id": "youtube.leanback.v4", "params": {"contentTarget": "v=<video-id>"}}`.
   The tested TV answered `returnValue: true` and YouTube came to the foreground. The
   app's own record (`com.webos.applicationManager/getAppInfo`) declares
   `deeplinkingParams` as `{"contentTarget":"$CONTENTID"}`: one slot for the content ID
   and none for a profile or account.
4. YouTube may open on its profile screen, and on the tested TV this launch raised it
   where a plain launch in the same conditions did not. The screen stays until someone
   picks a profile; waiting did not select one. Tell the user to pick: the requested
   video started on its own once they did. Do not send remote keys to choose a profile
   unless the user asks for a specific one and confirms what is highlighted.
5. Launching while YouTube is already in the foreground was not tested. The app declares
   `handlesRelaunch: false`, and a third-party report for webOS 4.10 says such a launch
   is ignored until the app is closed. If YouTube is already in front, say so and ask
   before closing it.

The LG's `screenId` cannot be read over DIAL: the status read,
`GET <Application-URL>/YouTube`, returned `403` with an empty body on the tested set.
That is why the cast route takes it from the TV code. See Limits.

## Verify the Result

- An accepted request is not playback. `200`, `returnValue: true`, DIAL `running`,
  Samsung `visible: true` and an LG foreground app of `youtube.leanback.v4` only show
  that YouTube is open.
- Lounge request, either brand: a fresh session (Samsung step 4 again) reports a
  `playlistModified` event whose `videoId` is the queued video. No `nowPlaying` event was seen in testing, so this
  confirms the queue, not the picture.
- Ask the user to confirm the title on screen before reporting success, and report
  the verified title and channel, not just the ID.
- After any uncertain response, read state and ask the user. Do not repeat the playback
  request or the launch.

## Limits

- Tested on one TV per brand, with one or two videos and one or two runs per route.
  Treat other models, firmware and YouTube app versions as unverified until checked. The
  LG cast runs came minutes after a profile had been chosen by hand, not after the TV
  had been off for a long time.
- The Samsung route and the LG cast route depend on YouTube's Lounge API, which is
  undocumented and can change or stop working without notice. A Lounge request leaves a
  remote-control client listed on the TV's YouTube session and replaces the current
  queue. How long a `screenId` from a TV code stays valid, and which YouTube account a
  video sent this way plays under, were not established.
- A `403` from a TV's DIAL server is final. The tested Samsung refused the YouTube launch
  and the tested LG refused even the status read. Those requests carried no `Origin`
  header, which YouTube's DIAL requirement says must be rejected (see Sources). Do not
  add a YouTube `Origin` header or otherwise present as another client to get past it;
  use the brand route above or report that the TV is not supported.
- No playlists, queue editing, pause, seek, search on the TV, account or profile
  selection, age or content filtering, or power-on.
- Other devices: use [Google Cast](../gadget-google-cast/SKILL.md) for Cast receivers and
  [Roku TVs and players](../gadget-roku-tvs-and-players/SKILL.md) for Roku deep links.
  Exact-video playback is not established here for Fire TV, Sony, VIZIO or Apple TV.

## Sources

- [casttube `YouTubeSession.py`](https://github.com/ur1katz/casttube/blob/master/casttube/YouTubeSession.py) — Lounge token, bind and `setPlaylist` requests (version 0.2.1).
- [ha-samsungtv-smart `samsungcast.py`](https://github.com/ollo69/ha-samsungtv-smart/blob/master/custom_components/samsungtv_smart/api/samsungcast.py) — reads `screenId` from `:8080/ws/app/YouTube` on Samsung TVs and hands it to casttube.
- [ytcast](https://github.com/MarcoLucidi01/ytcast) — how DIAL's `screenId` bridges to the Lounge API, and `pairing/get_screen` with a TV code when DIAL is unavailable; its DIAL requests send a YouTube `Origin` header.
- [RDK xdialserver `gdial-rest.c`](https://github.com/rdkcentral/xdialserver/blob/main/server/gdial-rest.c) — quotes the YouTube DIAL requirement that requests without an `Origin` header are rejected.
- [samsung-tv-ws-api](https://github.com/xchwarze/samsung-tv-ws-api) — Samsung REST application endpoints on port 8001.
- [home-assistant-lg-youtube](https://github.com/kiwaili/home-assistant-lg-youtube) — the `contentTarget` launch on webOS 4.10 and the already-open behavior.
- [bscpylgtv SSAP client](https://github.com/chros73/bscpylgtv) — registration, `getForegroundAppInfo` and `system.launcher/launch` with params.
- [oEmbed](https://oembed.com/) — the lookup format; YouTube's endpoint is `https://www.youtube.com/oembed`.
