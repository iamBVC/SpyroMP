# SpyroMP: Spyro the Dragon online co-op

## How to play

1. Extract the whole zip into a folder. Don't start the files from inside the zip.
2. The player who hosts the game starts `StartHost.bat`.
3. The other players start `StartClient.bat` and type the host's IP address.
   The game waits for the host on the title screen, then loads into the
   host's level by itself.

`StartHost.bat` asks for the host's name. `StartClient.bat` asks for the
player's name and the server's IP address. Pressing Enter reuses the last
value typed, which is saved in `name.txt` and `host.txt`.

## Bots

The host can start `StartBot.bat` for company: a bot joins the game, follows the
host, attacks the enemies nearby and hunts animals when it is hurt. It has no
window of the game, only a terminal that says what it is doing: close it to send
the bot away. Start it again for more: `StartBot.bat NAME`.

## Saving

The game saves by itself, in the slot you started or loaded, each time you come
back from a level to its home world. Players who join save the group's progress
on a card of their own (`card1_mp.mcd`), apart from their single-player saves.

## Networking

- **Same home network:** use the host's local IP address, for example
  `192.168.1.20`.
- **Over the Internet:** the host forwards UDP port 47300 on their router to
  their PC and gives the other players their public IP address. Or use a VPN
  such as Tailscale, ZeroTier or Radmin VPN, with the address it assigns.
- If Windows asks for firewall access for `spyro.exe`, allow it.

## Keyboard controls (player 1)

| Action | Keys |
| --- | --- |
| Move | W A S D or the arrow keys |
| Jump (X) | K or Space |
| Flame (Circle) | L |
| Charge (Square) | J |
| Look (Triangle) | I |
| L1 / R1 | Q / E |
| Camera (L2 / R2) | U / O |
| Pause (Start) | Enter |
| Inventory (Select) | Backspace |
| Microphone on/off | V |

A controller works too. With `spyro.example.toml` copied as `spyro.toml` (see
Settings below), left Shift also charges, the left mouse button flames and the
right one looks.

## Voice chat

Press V to talk, and V again to stop: the microphone is off until you turn it
on, and it stays off while you are alone in the game. Only players near your dragon hear you, louder the closer they are. The
player list shows whether your microphone is on, and who is talking. Use
headphones, or the others will hear themselves back. If the wrong microphone
is used, set `voice_mic` in `spyro.toml` (see below), or change the default
one in Windows. If the others hear you too softly, raise `voice_mic_gain` there
(2 is twice as loud); if too loudly, lower it (0.5 is half).

## Settings

`spyro.example.toml` lists every setting: keys, controller, audio and more.
To change them, copy it as `spyro.toml` in the same folder and edit it.

## Problems

Each game writes a log in the `logs` folder. If something doesn't work, send
it to whoever prepared the package.

## Notes

The disc image in the `disc` folder is a copy of the original game. Use it
only if you own the game.

The licenses of the open-source components built into `spyro.exe` are in the
`licenses` folder.
