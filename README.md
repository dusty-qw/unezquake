# unezQuake — Modernizing QuakeWorld Standards For Interested Parties
unezQuake is a fork of the ezQuake client that aims to bring more permissive standards and fun features to Quakeworld to help the game evolve in a positive way.

## Features
unezQuake has all of the latest ezQuake features, plus:

### Multiple Server Sessions (Windows and Linux (X11) only)

Connect to up to nine servers at once in a single client window. Each session has
its own connection, console, command history, and game state. Switching sessions
keeps the others connected.

Press **Ctrl+2** to open a fresh console, then connect to another server as usual.
Press **Ctrl+1** to return to your original session. **Ctrl+1 through Ctrl+9**
create or select the corresponding session. You can also use console commands
or bind your own keys, for example `bind F2 "session 2"`.

 * `session <1-9>` - Select a session, creating it if needed
 * `session_list` - List the current sessions
 * `close` - Close the current session
 * `session_close [1-9]` - Close a specific session, or the current one if no number is given
 * `cl_session_hotkeys` - Set to `0` to disable the Ctrl+number shortcuts

### Menu Overhaul

A redesigned menu brings Quick Play, server browsing, demos, and searchable
settings into a modern interface. Quick Play lists active servers with the
lowest ping first, while the server browser lets you search by server, map, or
player. The main menu features an animated map background, and the in-game menu
includes quick access to Resume, Disconnect, and Join/Observe controls.

 * `menu_scale` - Adjust menu size on top of automatic window scaling (0.5 to 3)
 * `menu_background` - Enable or disable the main menu's map background
 * `menu_background_map` - Space-separated list of background maps to be picked at random
 * `menu_classic` - Set to `1` to use the classic menus, or `0` for the new menus (default)

External QuakeC menus are optional. Install a compatible `menu.dat` in your game
directory, then run `forceqmenu 0` followed by `menu_restart`. To return to the
built-in menus, run `forceqmenu 1` followed by `menu_restart` (`1` is the default).
You can also select **Menu Source** and **Apply Menu Source** under Settings > Misc.
`menu_classic` selects the built-in menus and requires a client restart.
Missing or failed external menus fall back to that selection; Escape returns
from a built-in page opened over an external menu to the external menu.

### EZCSQC Antilag Support
unezQuake supports **NEW** EZCSQC antilag and extended prediction functionality, including enhanced weapon prediction, audio prediction, smoothing, and high-confidence explosion prediction. The default values are highly recommended.

 * `cl_predict_buffer` - how many frames are buffered before prediction is used. `"0"` is the fastest but will result in more errors like phantom rockets
 * `cl_predict_sound` - controls prediction of local movement feedback sounds
 * `cl_predict_projectiles` - controls EZCSQC projectile prediction
 * `cl_predict_explosions` - controls prediction of local own-rocket explosion effects, audio, and movement kick
 * `cl_predict_smoothview` - values between 0.1 and 2 will attempt to smooth fast position changes from packet loss or knockback
 * `cl_predict_weaponsound` - controls EZCSQC weapon sound prediction
 * `cl_predict_legacy` - makes the EZCSQC prediction path mimic legacy antilag timing.

### Spray Decals
unezQuake now has full support for spray decals in game. Place a spray.png image in qw/sprays and bind a key to +spray. 
128x128 maximum resolution. Larger images will be downscaled within the client.

 * `+spray` - displays a preview of your spray, commits on release
 * `cl_spray_show` - visibility of images. Use partial values to control opacity
 * `cl_spray_image` - the name of the image you wish to use
 * `cl_spray_image_path` - the path to your spray images
 * `cl_spray_size` - how large you want your spray image to appear in game
 * `cl_spray_preview_alpha` - how transparent your spray preview will appear
 * `cl_spray_colorize` - tint all sprays to match your color scheme
 * `cl_spray_distance` - how close you need to be from a surface to 

### Chat Emoticons

Display text smileys such as `:)`, `;)`, `^^`, and `<3`, and codes such as
`:fire:` and `:skull:`, as small images in chat. Enable them with
`cl_emoticons 1`; the default images are built into the client as a fallback.
To customize them, place an [`emoticons.pk3`](misc/emoticons/emoticons.pk3) pack
or loose files under `textures/emoticons/` in your `qw` directory before
starting the client. Installed files take precedence over the built-in defaults.

 * `cl_emoticons` - `1` enables emoticons; `0` leaves chat as text (default)
 * Country codes such as `:br:` and `:us:` use the flags from `scoreboard_flags.pk3`, if installed
 * Smileys and codes without a loaded image remain as text

### Extra Scoreboard Colors

The `color` command now accepts values from `0` to `34`, including 18 extra
colors for scoreboard color bars and fills. Use `color <top> [bottom]` to set
both colors, or pass one value to use it for both. For example, `color 20 24`
sets a Cyan top and Magenta bottom; `color 28` uses Gold for both.

| Value | Color |
| --- | --- |
| 17 | Lime |
| 18 | Neon Green |
| 19 | Spring Green |
| 20 | Cyan |
| 21 | Sky Blue |
| 22 | Azure |
| 23 | Violet |
| 24 | Magenta |
| 25 | Hot Pink |
| 26 | Coral |
| 27 | Crimson |
| 28 | Gold |
| 29 | Teal |
| 30 | Mint |
| 31 | Light Violet |
| 32 | Navy |
| 33 | Pure White |
| 34 | Silver |

### Improved Player Prediction / Movement

 * `cl_predict_lerp` - interpolate errors in player prediction
 * `cl_predict_scale` - reduces player jitter while strafing when enabled (1 = on, 0 = off)
 * `cl_debug_local_prediction_errors` - prints local prediction errors
 * `cl_debug_remote_prediction_errors` - prints prediction errors for other players

### New Gameplay Features

 * `cl_autohop` - queue jumps automatically when holding +jump
 * `cl_autoshownick` - triggers shownick automatically when looking towards a teammate  
 * `cl_easyaircontrol` - experimental input handling for controller/joystick (only works in prewar)
 * `cl_model_height` - ability to set custom height of models/simpleitems
 * `cl_safestrafe` - use SOCD without violating rules or triggering detection
 * `cl_safeswitch` - switches to a non-LG weapon when entering water (does not prevent discharge)
    * `cl_safeswitch_order "7 5 2 1"` - set a custom weapon order (default is `""`)
 * `cl_smartspawn` - uses jump to spawn even when pressing +attack
 * `r_teammateskincolors_enable` - enable custom skin colors for teammates
    * `r_teammateskincolor[1-6] "R G B substring1 substring2 ..."` - any teammate matching the substrings will be colored accordingly

### Additional Input Support

 * `cl_delay_input` - Simulate input lag - Delay mouse input in milliseconds
 * `m_accel_type` - Native Raw Accel integration. Use your favorite accel curve and settings
    * `m_accel_smooth` - EMA-based input smoothing applied before accel curves
    * `m_accel_smooth_halflife` - Alternative time-based smoothing using exponential decay
    * `m_accel_cap_type` - Specify if sens caps should apply to input or output (default)
    * `m_accel_distance_mode` - Distance calculation method
    * `m_accel_legacy` - Use legacy accel calculations or Raw Accel's "Gain" method

### New EyeCandy Customizations

 * `r_explosion_color` - Set color of blob explosions (r_explosionType 6)
 * `r_explosion_scale` - Set size of blob explosions
 * `r_explosion_sparks` - Show or hide explosion sparks of blob explosions

### Hud and Scoreboard Enhancements

 * `crosshairvec` - enable custom vector-style crosshair. Relies on existing crosshair size, position, `crosshaircolor`, and `crosshairalpha` settings
    * `crosshairvec_up`, `crosshairvec_down`, `crosshairvec_left`, `crosshairvec_right` - set the length of each crosshair arm
    * `crosshairvec_gap` - set the empty space between the center and the arms
    * `crosshairvec_thickness` - set the thickness of the arms and rings
    * `crosshairvec_dot` - set the size of the center dot; `0` disables it
    * `crosshairvec_ring`, `crosshairvec_innerring` - set the outer and inner ring sizes; `0` disables a ring
    * `crosshairvec_outline` - set the outline width; `0` disables it
    * `crosshairvec_outline_color "R G B A"` - set the outline color and opacity
 * `hud_[element]_border x` - sets a border of "x" thickness around any hud element  
    * `hud_[element]_border_color "R G B A"` - set color of border
    * `hud_[element]_border_radius` - give your hud elements rounded corners
 * `nick <alias> "name[, name2, name3]` - nickname overrides for scoreboard, tracker, teaminfo
    * `nicklist`
    * `nickedit`
    * `nick_clear`
    * `nick_clearall`
    * `scr_scoreboard_nick_names` - show /nick overrides in scoreboard
    * `scr_scoreboard_nick_color` - text color used for /nick overrides
 * `r_tracker_iconoverlay` - powerup icons are drawn on top of the weapon icon in the tracker 
 * `scr_autoid_ingame` - see autoID for teammates while playing
    * `scr_autoid_ingame_namelength`
    * `scr_autoid_ingame_weapon`
    * `scr_autoid_ingame_armor_health`
 * `scr_scoreboard_scale` - size the scoreboard. Convenient when using high console resolutions
 * `scr_scoreboard_showtracking` - see who spectators are following in the scoreboard (experimental)
    * `scr_scoreboard_showtracking_format`
    * `scr_scoreboard_showtracking_namewidth`
    * `scr_scoreboard_showtracking_scale`
    * `scr_scoreboard_showtracking_x`
    * `scr_scoreboard_showtracking_y`
 * `scr_teaminfo_mega_color` - change color of health in teamoverlay value if > 100 hp
 * `scr_teaminlay` - KTX independent teamoverlay with experimental MM2 enhancements
 * `vid_postprocess_text` - Control whether text is postprocessed by gamma/contrast

### Other Miscellaneous Fixes

 * `auto_retrack` - spectator tracking persists across map changes
 * Model outlines aren't drawn if POV is inside of a model (such as a spawn marker)
 * No more rulesets - client directly reports controversial features and "clear" if none are used

## Support

Need help with using unezQuake? Contact Dusty in #dev-corner on [discord][discord]

## Reverse QTV streaming

The ezQuake server can initiate a stream to QTV-Go. Put the proxy's
address and the shared 64-digit hexadecimal key in a private local
configuration file. In the combined client and server build, run
`exec reverse.cfg` from the local console or use `+exec reverse.cfg` at
startup. The automatically loaded `server.cfg` runs in the server command
buffer, where the key command is rejected.

```cfg
qtv_reverse_address proxy.example.net:28000
qtv_reverse_secret "<64 hexadecimal digits>"
```

On QTV-Go, set `qtv_reverse_secret` to the same key and set `address` to the
proxy's public `host:port` for spectator links. For the reverse TCP connection,
use a hostname, an IPv4 address, or a bracketed IPv6 address such as
`[2001:db8::1]:28000`. For a hostname with both A and AAAA records, the server
tries IPv4 addresses first. The proxy's public address can use a different
address family from the reverse connection. The handshake authenticates the
source to QTV-Go. Use a trusted network or an authenticated encrypted tunnel
for the connection. Keep the key out of command-line arguments and RCON
because those can be logged.

The server connects after loading a map and retries automatically after a
disconnect. The UDP `status 32` query reports the stream using the proxy's
public address.
Set `qtv_reverse_address ""` to disable it. `qtv_streamport` and
`qtv_maxstreams` control incoming QTV pulls.

### Unix socket

When ezQuake and QTV-Go run on the same POSIX host, they can use a Unix socket
for the reverse connection. QTV-Go reads the socket path and shared key from
`qtv.cfg` at startup.

```cfg
qtv_reverse_unix_socket "/var/run/qtv/reverse.sock"
qtv_reverse_secret "<64 hexadecimal digits>"
listen_address ":28000"
address "proxy.example.net:28000"
```

Use a private `reverse.cfg` with the matching endpoint and key. Load it
with `+exec reverse.cfg` when starting ezQuake.

```cfg
qtv_reverse_address "unix:/var/run/qtv/reverse.sock"
qtv_reverse_secret "<64 hexadecimal digits>"
```

Create the socket directory before starting QTV-Go. It must belong to the
account running QTV-Go, with group and other write permissions disabled. Mode
`0700` works when both processes run as the same user. With separate accounts,
grant ezQuake permission to traverse the directory and connect to the socket.

Spectators still connect to QTV-Go over TCP. `listen_address` configures the
TCP listener, and `address` gives the public `host:port` advertised to
spectators.

## Compiling

On Linux, `./build-linux.sh` produces an ezQuake binary in the top directory. 

For a more in-depth description of how to build on all platforms, have a look at 
[BUILD.md](BUILD.md).


 [nQuake]: http://nquake.com/
 [webchat]: http://webchat.quakenet.org/?channels=#ezquake
 [IRC]: irc://irc.quakenet.org/#ezquake
 [forum]: http://www.quakeworld.nu/forum/8
 [qtv]: http://qtv.quakeworld.nu/
 [nightly]: https://builds.quakeworld.nu/ezquake/snapshots/
 [releases]: https://github.com/ezQuake/ezquake-source/releases
 [issues]: https://github.com/ezQuake/ezquake-source/issues
 [homepage]: https://ezquake.com
 [discord]: http://discord.quake.world/
