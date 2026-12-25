Name:       harbour-netzmesser
Version:    0.4.0
Release:    1
Summary:    Measures mobile and Wi-Fi reception and tests the connection
License:    GPLv3
URL:        https://github.com/Roterfux/harbour-sailauto
Source0:    %{name}-%{version}.tar.bz2
Requires:   sailfishsilica-qt5 >= 0.10.9
Requires:   libkeepalive
BuildRequires: pkgconfig(sailfishapp) >= 1.0.2
BuildRequires: pkgconfig(Qt5Core)
BuildRequires: pkgconfig(Qt5Qml)
BuildRequires: pkgconfig(Qt5Quick)
BuildRequires: pkgconfig(Qt5DBus)
BuildRequires: pkgconfig(Qt5Network)

%description
Shows signal strength, signal quality and band of the mobile network cell in
use and of the Wi-Fi network, tests the internet connection, records one-minute
measurements and compares them. Changes no network setting.

%prep
%autosetup

%build
%qmake5 %{name}.pro
%make_build

%install
%qmake5_install

%files
%{_bindir}/%{name}
%{_datadir}/%{name}/
%{_datadir}/applications/%{name}.desktop
%{_datadir}/icons/hicolor/*/apps/%{name}.png
