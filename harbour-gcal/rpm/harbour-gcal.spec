Name:       harbour-gcal
Version:    0.1.0
Release:    1
Summary:    Google Calendar agenda for Sailfish OS
License:    GPLv3
URL:        https://github.com/Roterfux/harbour-sailauto
Source0:    %{name}-%{version}.tar.bz2
Requires:   sailfishsilica-qt5 >= 0.10.9
Requires:   qt5-qtdeclarative-import-localstorage
BuildRequires: pkgconfig(sailfishapp) >= 1.0.2
BuildRequires: desktop-file-utils

%description
Read-only Google Calendar agenda. Signs in with Google's device flow
(you enter a code on any browser), shows upcoming events of all your
calendars. Not affiliated with Google.

%prep
%setup -q -n %{name}-%{version}

%build
%qmake5
%make_build

%install
%qmake5_install
desktop-file-install --delete-original --dir %{buildroot}%{_datadir}/applications %{buildroot}%{_datadir}/applications/*.desktop

%files
%defattr(-,root,root,-)
%{_datadir}/%{name}
%{_datadir}/applications/%{name}.desktop
%{_datadir}/icons/hicolor/*/apps/%{name}.png
