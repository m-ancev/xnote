# Building the standalone Fedora RPM

Build from a trusted checkout on Fedora 45. Install the build tools once.

```sh
sudo dnf install git rpm-build redhat-rpm-config gcc make autoconf automake libtool gettext-devel intltool gtk4-devel libadwaita-devel gtksourceview5-devel dbus-daemon python3
packaging/fedora/build.sh
```

The script packages the committed HEAD, runs the checks and writes local
unsigned source and binary RPMs under `dist/`. Inspect the build output,
quit XNote and back up `${XDG_CONFIG_HOME:-$HOME/.config}/xnote` before
installing a newer build with `sudo dnf install ./dist/x86_64/xnote-3.3.5-4.local.fc45.x86_64.rpm`.
Substitute the new filename after a release bump. Remove with
`sudo dnf remove xnote`. The app uses the same profile as upstream.
The package omits the backup helper, scheduled jobs and extensions.

## Maintaining the fork

Keep origin pointed at the fork and upstream at https://github.com/spencernorton/xnote.git.
Fetch upstream, branch from the fork's main and merge upstream/main into the
topic branch. Review changes to the serializer, keyboard shortcuts, defaults
and window lifecycle. Update Version for new upstream releases and increment
Release for local rebuilds. Open pull requests against m-ancev/xnote.

Before upgrading, run the RPM build and check a disposable profile. Paste
a PNG between text lines, resize, close the last window and confirm the
process exits. Relaunch and verify the image and text. Check that deleting
a nonempty note asks for confirmation. Never test with personal notes.

## Before switching versions

Quit XNote and run `xnote-snapshot`. This creates a private verified copy
under the XDG state directory and prints the command for reopening that
copy with this build. The snapshot contains your notes, including deleted
notes, in unencrypted files. It stays there until you remove it. Running
the command supplied opens the copy as an independent editable profile.
Older editors can still drop embedded images when they save.

Test image handling with a disposable display from the configured tree.

```sh
gcc -Wno-deprecated-declarations tests/image-drop.c src/xpad-text-buffer.o $(pkg-config --cflags --libs gtksourceview-5 libadwaita-1) -o tests/image-drop
xvfb-run -a ./tests/image-drop
```
