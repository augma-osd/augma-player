# Windows desktop player

Run `Augma-Player-Setup-x64.exe` as administrator to install into Program Files.
Choose Open with entries during setup; `.ts` is unchecked because it is also
used for TypeScript. Windows controls the default application. Uninstall from
Windows installed apps or the Start menu.

For portable use on 64-bit Windows 10/11, extract the **entire**
`Augma-Player-Portable-x64.zip` into one directory and double-click
`augma-player-ui.exe`. No MSYS2 installation, PATH change, or separate
DLL download is required. You can also pass a recording as its first argument. The adjacent
`augma-player.exe` is the resident backend; `tlvdemux.exe` remuxes TLV
streams for libmpv.
For TLV recordings and live streams, the audio control switches broadcast
audio tracks through the remuxer.
For dual-mono TLV it also cycles stereo, main and secondary audio.
For TS, the audio control uses broadcast component metadata to switch tracks
and dual-mono channels.
After switching, the launcher receives the selected audio track and channel
mode from the player.
During live playback the launcher receives interruption and recovery events
when video presentation stops and resumes.

Use Setup if you want Start menu, uninstallation and selectable Explorer
file associations; the portable ZIP does not modify the registry.
