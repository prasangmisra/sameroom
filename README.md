# SameRoom (prototype)

An Audio Unit for Logic Pro. A producer in one city runs the session, a singer in another just sings, and the vocal records straight onto the producer's track, in time and at full quality.

## Download
**[Download SameRoom for Mac](https://github.com/prasangmisra/sameroom/releases/latest/download/SameRoom-mac.zip)** (Apple silicon and Intel, macOS 11 or later)

This repository is private, so the link only works when you are signed in to a GitHub account that has access to it. Anyone else needs to be sent the zip.

1. Unzip it and move `SameRoom.component` to `~/Library/Audio/Plug-Ins/Components`. In Finder, choose Go > Go to Folder and paste that path.
2. SameRoom isn't notarized by Apple, so macOS may block a downloaded copy. If it does, run this in Terminal:
   ```bash
   xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/Components/SameRoom.component
   ```
3. Quit and reopen Logic Pro.

Both people need the same version.

## How it hides the delay
The producer's mix is stored on the singer's computer the first time each section plays. On the next pass the singer's copy starts slightly *ahead* of the producer's Logic, by enough to cover the internet delay both ways. The vocal therefore reaches Logic at the moment its playhead gets to that spot. Normal recording, punch-in and cycle recording work because, to Logic, the vocal is simply arriving live.

Vocals travel as uncompressed 24-bit audio. Lost packets are resent before they are needed. Both computers also keep a WAV of every pass in `Music/SameRoom Takes`, including anything that came too late for Logic.

## Producer setup
1. Put the backing tracks in a summing Track Stack. Leave the vocal track out of it, otherwise the singer hears themselves twice.
2. Add a send at 0 dB from the stack to an unused bus, for example Bus 20.
3. On the aux that Logic creates for Bus 20, insert **Audio Units > SameRoom > SameRoom** and choose *I'm the producer*.
4. Set that aux's output to another unused bus, for example Bus 21. If Logic creates an aux for Bus 21, set its output to No Output.
5. Create an audio track with input Bus 21 and arm it. This is the vocal track.

## Singer setup
1. Use the same project sample rate as the producer.
2. Create an audio track with your microphone as input. Insert SameRoom, choose *I'm the singer*, and turn on input monitoring (I). There is no need to press play or record.
3. Hear your own voice from your audio interface's direct monitoring, or use *My voice in headphones*.
4. Hold the headphones against the microphone and press *Measure my interface delay*. Repeat this if you change buffer size or interface.

## Connecting
1. The producer presses *Create code* and tells the singer the short code, for example K7QM-4XPT.
2. The singer types it in and presses *Connect now*. Both sides connect by themselves.

A code works once and expires after an hour. One wrong try cancels it, so just create a new one. The **x** ends the connection for both.

Audio goes directly between the two computers when their networks allow it, and through a relay when they don't. It is encrypted either way. If the code service can't be reached, the producer gets a long invite to send in a chat instead.

## Recording
1. Play the section once. The plugin shows *Loading this section*. Bouncing the project should load it all at once.
2. Play it again and it shows *Take*. Record and punch as usual.
3. Start playback a bar or two early. The singer joins a second or two into the song, because of the head start.

## Check the alignment once
On the producer's side tick *Send test click instead of vocal*, record a few seconds on the vocal track, and zoom in. A click should sit on each whole second of the project's sample count. If it is late by N samples, set *Move vocal earlier* to N.

## Known limits
- A network that blocks UDP altogether will not work, even with the relay.
- If the project changes tempo inside a cycle region, the jump back may break the take.
- While stopped, the producer can talk to the singer only through a microphone routed to Bus 20.

## Building
`cmake -S . -B build && cmake --build build --config Release`, then `ctest --test-dir build`. Add `-DSAMEROOM_INSTALL=ON` to the first command to install the AU in `~/Library/Audio/Plug-Ins/Components`, with Logic closed.

Short codes and the relay need the small Cloudflare service in `service/`. To use your own, copy `wrangler.example.jsonc` to `wrangler.jsonc`, deploy it, and build with `-DSAMEROOM_SERVICE=https://your-service`. Without it, the plugin uses the long invites.
