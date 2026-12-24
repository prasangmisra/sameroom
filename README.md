# SameRoom (prototype)

An Audio Unit for Logic Pro. A producer in one city runs the session, a singer in another just sings, and the vocal records straight onto the producer's track, in time and at full quality.

## Download
**[Download the SameRoom installer for Mac](https://github.com/prasangmisra/sameroom/releases/latest/download/SameRoom-mac.pkg)** (Apple silicon and Intel, macOS 11 or later)

1. Save your work and quit Logic Pro.
2. Double-click `SameRoom-mac.pkg`. SameRoom isn't notarized by Apple, so macOS will block it the first time. Open **System Settings > Privacy & Security**, scroll down and click **Open Anyway**.
3. Click through the installer, then open Logic Pro.

It installs for your user account, in `~/Library/Audio/Plug-Ins/Components`, and replaces any older version there. Both people should use the same version. It is shown at the bottom of the plugin.

To install by hand instead, get `SameRoom-mac.zip` from the [latest release](https://github.com/prasangmisra/sameroom/releases/latest), unzip it into that folder, and run `xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/Components/SameRoom.component` in Terminal if macOS blocks it.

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
3. Wear headphones, not speakers. You hear yourself as soon as input monitoring is on. If your audio interface also plays your voice (direct monitoring), set *My voice in headphones* to 0 so you don't hear it twice.
4. Press *Measure my interface delay*, then hold the headphones against the microphone until it finishes. Repeat this if you change buffer size or interface.

## Connecting
1. The producer presses *Create code* and tells the singer the short code, for example K7QM-4XPT.
2. The singer types it in and presses *Connect now*. Both sides connect by themselves.

A code works once and expires after an hour. One wrong try cancels it, so just create a new one. The **x** ends the connection for both.

Audio goes directly between the two computers when their networks allow it, and through a relay when they don't. It is encrypted either way. If the code service can't be reached, the producer gets a long invite to send in a chat instead.

## Recording
The panel on the producer's side shows these three steps, names the bars, and says when to stop.

1. **Singer sings.** Move the playhead about 4 bars before the part you want. Press Play, not Record. The producer hears the vocal late, but it is saved in time. Press Stop about 3 seconds after the last line.
2. **Load the vocal.** The panel shows which bars were sung. Press *Play back last vocal*.
3. **Record it.** Click R on the vocal track, move the playhead to the bar the panel names, and press Record. It counts down, then says *Press Stop now*. Afterwards press *Back to live singer*.

Bar numbers become minutes and seconds if the song changes time signature.

**Live, for punching in**
1. Play the section once so the singer's computer can load it. Bouncing the project should load it all at once.
2. Stop, go back to the same spot and play again. When it shows *Take*, record and punch as usual.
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
