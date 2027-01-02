Name:       harbour-netzmesser
Version:    0.5.0
Release:    1
Summary:    Measures mobile and Wi-Fi reception and tests the connection
License:    GPLv3
URL:        https://github.com/Roterfux/harbour-sailauto
Source0:    %{name}-%{version}.tar.bz2
Requires:   sailfishsilica-qt5 >= 0.10.9
Requires:   libkeepalive
# creates the group sailfish-radio
Requires:   sailfish-setup
BuildRequires: pkgconfig(sailfishapp) >= 1.0.2
BuildRequires: pkgconfig(Qt5Core)
BuildRequires: pkgconfig(Qt5Qml)
BuildRequires: pkgconfig(Qt5Quick)
BuildRequires: pkgconfig(Qt5DBus)
BuildRequires: pkgconfig(Qt5Network)
BuildRequires: pkgconfig(keepalive)

%description
Shows signal strength, signal quality and band of the mobile network cell in
use and of the Wi-Fi network, tests the internet connection, records one-minute
measurements and compares them. On request a background service logs network
outages and restarts the mobile network when it does not come back.

%prep
%autosetup

%build
%qmake5 %{name}.pro VERSION=%{version}
%make_build
cd modemneustart
%qmake5 modemneustart.pro
%make_build

%install
%qmake5_install
cd modemneustart
%qmake5_install

%preun
if [ "$1" = 0 ]; then
    systemctl-user disable --now harbour-netzmesser-protokoll.service >/dev/null 2>&1 || :
fi

%files
%{_bindir}/%{name}
%attr(2755,root,sailfish-radio) %{_libexecdir}/%{name}-modemneustart
%{_userunitdir}/%{name}-protokoll.service
%{_datadir}/%{name}/
%{_datadir}/applications/%{name}.desktop
%{_datadir}/icons/hicolor/*/apps/%{name}.png
