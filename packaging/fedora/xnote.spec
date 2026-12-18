Name: xnote
Version: 3.3.5
Release: 4.local%{?dist}
Summary: Standalone GTK sticky notes with embedded images
License: GPL-3.0-or-later
URL: https://github.com/m-ancev/xnote
Source0: %{name}-%{version}.tar.gz
BuildRequires: redhat-rpm-config, gcc, make, autoconf, automake, gettext-devel, intltool, libtool
BuildRequires: pkgconfig(gtk4), pkgconfig(libadwaita-1), pkgconfig(gtksourceview-5)
BuildRequires: dbus-daemon, python3

%description
Independent sticky notes with inline PNG storage and minimal window controls.

%prep
%autosetup
%build
autoreconf -fi
%configure
%make_build GO=
%check
python3 tests/public-check.py
make check GO=
%install
%make_install GO=
install -m755 packaging/fedora/xnote-snapshot %{buildroot}%{_bindir}/xnote-snapshot
rm -f %{buildroot}%{_mandir}/man1/xnote-cloud-backup.1
%files
%license COPYING NOTICE src/COPYING.LESSER
%{_bindir}/xnote
%{_bindir}/xnote-snapshot
%{_datadir}/applications/xnote.desktop
%{_datadir}/metainfo/tech.norvi.xnote.metainfo.xml
%{_datadir}/icons/hicolor/*/apps/xnote*.svg
%{_datadir}/xnote
%{_datadir}/locale/*/LC_MESSAGES/xnote.mo
%{_mandir}/man1/xnote.1*
