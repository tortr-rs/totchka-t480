# totchka-t480

A FreeBSD X11 session with sage borders, mouse chords, st, and Super+D for dmenu.

Install the FreeBSD packages as root with `pkg install xorg sterm dmenu xbindkeys`.
From the cloned repository, run `sh install-t480.sh` as your desktop user.
The installer builds totchka, backs up existing settings, and configures startx.

Start mouse gestures on a window border. Left drag moves and right drag resizes.
Left + middle opens st, left + right lowers the window, and middle + right
requests close. The terminal chord also works on the bare desktop.
