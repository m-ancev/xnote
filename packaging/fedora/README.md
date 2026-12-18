# Building the standalone Fedora RPM

Build from a trusted checkout on Fedora 45. Install the build tools once.

```sh
sudo dnf install git rpm-build redhat-rpm-config gcc make autoconf automake libtool gettext-devel intltool gtk4-devel libadwaita-devel gtksourceview5-devel dbus-daemon python3
packaging/fedora/build.sh
```

The script packages the committed HEAD, runs the checks and writes local
unsigned source and binary RPMs under `dist/`. Inspect the build output,
quit XNote and back up `${XDG_CONFIG_HOME:-$HOME/.config}/xnote` before
installing a newer build with `sudo dnf install ./dist/x86_64/xnote-3.3.5-3.local.fc45.x86_64.rpm`.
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

## Editing issues to track

1. Paste a picture, press Backspace, undo, then close and reopen. The image
   can become a replacement character. Add an undo regression test before
   changing how the editor stores images.
2. Keep the original encoded record if decoding fails. The current fallback
   writes a placeholder on the next save.
3. Profile several large screenshots before changing storage. Inline PNGs
   keep backups self-contained, but Base64 adds about a third to their size.
