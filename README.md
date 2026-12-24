# SameRoom (prototype)

An Audio Unit for Logic Pro. A producer in one city runs the session, a singer in another just sings, and the vocal records straight onto the producer's track, in time and at full quality.

## Download
**[Download the SameRoom installer for Mac](https://github.com/prasangmisra/sameroom/releases/latest/download/SameRoom-mac.pkg)** (Apple silicon and Intel, macOS 11 or later)

1. Save your work and quit Logic Pro.
2. Double-click `SameRoom-mac.pkg`. SameRoom isn't notarized by Apple, so macOS will block it the first time. Open **System Settings > Privacy & Security**, scroll down and click **Open Anyway**.
3. Click through the installer, then open Logic Pro.

It installs for your user account, in `~/Library/Audio/Plug-Ins/Components`, and replaces any older version there. Both people need the same version. It is shown at the bottom of the plugin.

To install by hand instead, get `SameRoom-mac.zip` from the [latest release](https://github.com/prasangmisra/sameroom/releases/latest), unzip it into that folder, and run `xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/Components/SameRoom.component` in Terminal if macOS blocks it.

## How it lands in time
Live, the producer hears the singer a little late, because the song goes out over the internet and the voice comes back. While recording, every moment of the voice is stamped with the song position the singer heard at that moment. The recording therefore goes back to exactly that spot in the song, however long it took to arrive.

Recordings travel as uncompressed 24-bit audio, and lost packets are resent until everything has arrived. Both computers keep an identical WAV of every recording in `Music/SameRoom Takes`. Nothing is saved while Record is off.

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
The producer can talk, play the song and rehearse freely. Nothing is saved until Record is on. The panel shows these steps, names the bars, and says when to stop.

1. **Record the singer.** Mute your talk mic, so it doesn't go into the song. Press *Record singer*, move the playhead about 4 bars before the part, and press Play. Press Stop about 3 seconds after the last line, which also switches Record off. You can also press Record while the song is playing, to keep only a stretch of it.
2. **Check it.** The recording appears as a waveform, with its bars and length. The last 10 are kept in the plugin, for up to 40 minutes in all, and **<** and **>** go through them.
3. **Put it on the track**, in either of two ways:
   - Drag the waveform onto the vocal track, at the bar shown above it. The file begins exactly on that bar. *Show file* gives the same file in Finder.
   - Press *Play it onto the track*, click R on the vocal track, and press Record in Logic from the bar the panel names. It counts down, then says *Press Stop now*. Afterwards press *Back to live singer*.

If the song changes time signature, minutes and seconds are shown instead of bars, and the file begins at the start of the song.

## Check the alignment once
This matters for *Play it onto the track*. On the producer's side tick *Send test click instead of vocal*, record a few seconds on the vocal track, and zoom in. A click should sit on each whole second of the project's sample count. If it is late by N samples, set *Move vocal earlier* to N.

## Known limits
- A network that blocks UDP altogether will not work, even with the relay.
- The singer hears the song slightly behind the producer. If the song stops right after the last note, the end of the recording is missing.
- If the project changes tempo inside a cycle region, the jump back may break the recording.
- While stopped, the producer can talk to the singer only through a microphone routed to Bus 20.

## Building
`cmake -S . -B build && cmake --build build --config Release`, then `ctest --test-dir build`. Add `-DSAMEROOM_INSTALL=ON` to the first command to install the AU in `~/Library/Audio/Plug-Ins/Components`, with Logic closed.

Short codes and the relay need the small Cloudflare service in `service/`. To use your own, copy `wrangler.example.jsonc` to `wrangler.jsonc`, deploy it, and build with `-DSAMEROOM_SERVICE=https://your-service`. Without it, the plugin uses the long invites.
