#!/usr/bin/env python3
"""Fake BlueZ with one BLE OBD2 adapter, for testing SailAuto's BLE mode
without hardware. Runs on the SESSION bus; start SailAuto with
SAILAUTO_BLE_BUS=session.

    dbus-run-session -- sh -c 'python3 tools/fake_bluez.py & SAILAUTO_BLE_BUS=session harbour-sailauto'

Needs dbus-next (pip install dbus-next).
--layout elm    : ELM327 over service fff0 (notify fff1, write fff2), the usual clone
--layout xtool  : unknown own protocol: answers every write with binary bytes
--layout nochan : only standard services (no data channel)
--layout secure : ELM327, but notify only after pairing (NotPermitted before)
--layout nus    : Nordic UART like the XTOOL AD20: 6e400002 is silent, ELM327 answers on 6e400004
"""
import argparse
import asyncio
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from elm327_sim import Elm  # noqa: E402

from dbus_next import Variant, DBusError  # noqa: E402
from dbus_next.aio import MessageBus  # noqa: E402
from dbus_next.service import ServiceInterface, method, dbus_property, PropertyAccess  # noqa: E402

BASE = "-0000-1000-8000-00805f9b34fb"
ADAPTER = "/org/bluez/hci0"
DEV = ADAPTER + "/dev_11_22_33_44_55_66"


def uuid16(u):
    return "0000" + u + BASE


class ObjectManager(ServiceInterface):
    def __init__(self, world):
        super().__init__("org.freedesktop.DBus.ObjectManager")
        self.world = world

    @method()
    def GetManagedObjects(self) -> "a{oa{sa{sv}}}":
        return self.world.objects()


class Adapter(ServiceInterface):
    def __init__(self, world):
        super().__init__("org.bluez.Adapter1")
        self.world = world

    @method()
    def StartDiscovery(self):
        print("fake: StartDiscovery", flush=True)
        asyncio.get_event_loop().call_later(2.0, self.world.appear)

    @method()
    def StopDiscovery(self):
        print("fake: StopDiscovery", flush=True)

    @method()
    def SetDiscoveryFilter(self, f: "a{sv}"):
        pass

    @dbus_property(access=PropertyAccess.READ)
    def Powered(self) -> "b":
        return True


class Device(ServiceInterface):
    def __init__(self, world):
        super().__init__("org.bluez.Device1")
        self.world = world
        self.connected = False
        self.resolved = False

    @method()
    def Connect(self):
        print("fake: Connect", flush=True)
        self.connected = True
        self.emit_properties_changed({"Connected": True})

        def resolve():
            self.resolved = True
            self.world.add_gatt()
            self.emit_properties_changed({"ServicesResolved": True})
        asyncio.get_event_loop().call_later(1.0, resolve)

    @method()
    def Pair(self):
        print("fake: Pair", flush=True)
        self.world.paired = True

    @dbus_property(access=PropertyAccess.READ)
    def Paired(self) -> "b":
        return self.world.paired

    @dbus_property()
    def Trusted(self) -> "b":
        return self.world.trusted

    @Trusted.setter
    def Trusted(self, v: "b"):
        self.world.trusted = v

    @method()
    def Disconnect(self):
        print("fake: Disconnect", flush=True)
        self.connected = False
        self.resolved = False

    @dbus_property(access=PropertyAccess.READ)
    def Address(self) -> "s":
        return "11:22:33:44:55:66"

    @dbus_property(access=PropertyAccess.READ)
    def Name(self) -> "s":
        return self.world.name

    @dbus_property(access=PropertyAccess.READ)
    def Connected(self) -> "b":
        return self.connected

    @dbus_property(access=PropertyAccess.READ)
    def ServicesResolved(self) -> "b":
        return self.resolved


class Service(ServiceInterface):
    def __init__(self, uuid):
        super().__init__("org.bluez.GattService1")
        self.uuid = uuid

    @dbus_property(access=PropertyAccess.READ)
    def UUID(self) -> "s":
        return self.uuid


class Char(ServiceInterface):
    def __init__(self, world, uuid, service, flags, on_write=None):
        super().__init__("org.bluez.GattCharacteristic1")
        self.world, self.uuid, self.service, self.flags, self.on_write = world, uuid, service, flags, on_write
        self.value = b""

    @method()
    def StartNotify(self):
        print("fake: StartNotify", self.uuid, flush=True)
        if self.world.layout == "secure" and not self.world.paired:
            raise DBusError("org.bluez.Error.NotPermitted", "Not paired")

    @method()
    def StopNotify(self):
        pass

    @method()
    def WriteValue(self, value: "ay", options: "a{sv}"):
        if self.on_write:
            self.on_write(bytes(value))

    def notify(self, data):
        for i in range(0, len(data), 20):
            self.value = data[i:i + 20]
            self.emit_properties_changed({"Value": self.value})

    @dbus_property(access=PropertyAccess.READ)
    def UUID(self) -> "s":
        return self.uuid

    @dbus_property(access=PropertyAccess.READ)
    def Service(self) -> "o":
        return self.service

    @dbus_property(access=PropertyAccess.READ)
    def Flags(self) -> "as":
        return self.flags

    @dbus_property(access=PropertyAccess.READ)
    def Value(self) -> "ay":
        return self.value


class World:
    def __init__(self, bus, layout, name):
        self.bus, self.layout, self.name = bus, layout, name
        self.paired = False
        self.trusted = False
        self.ifaces = {}  # path -> [iface]
        self.elm = Elm("P0420", True)
        self.add("/", ObjectManager(self))
        self.add(ADAPTER, Adapter(self))
        self.device = None

    def add(self, path, iface):
        self.bus.export(path, iface)
        self.ifaces.setdefault(path, []).append(iface)

    def appear(self):
        if self.device:
            return
        print("fake: device appears", flush=True)
        self.device = Device(self)
        self.add(DEV, self.device)

    def add_gatt(self):
        if DEV + "/service0001" in self.ifaces:
            return
        self.add(DEV + "/service0001", Service(uuid16("1800")))
        self.add(DEV + "/service0001/char0002", Char(self, uuid16("2a00"), DEV + "/service0001", ["read"]))
        if self.layout == "nochan":
            return
        if self.layout in ("nus", "silent"):  # silent: like the XTOOL AD20, never a byte back
            nus = lambda n: "6e40000%d-b5a3-f393-e0a9-e50e24dcca9e" % n
            svc = DEV + "/service0010"
            self.add(svc, Service(nus(1)))
            self.notify_char = Char(self, nus(3), svc, ["notify"])
            self.add(svc + "/char0011", self.notify_char)
            self.add(svc + "/char0013", Char(self, nus(2), svc, ["write-without-response", "write"], lambda d: None))
            self.ch4 = Char(self, nus(4), svc, ["write-without-response", "write", "notify"], self.on_write4)
            self.add(svc + "/char0015", self.ch4)
            return
        svc = DEV + "/service0010"
        self.add(svc, Service(uuid16("fff0") if self.layout in ("elm", "secure") else "e7810a71-73ae-499d-8c15-faa9aef0c3f2"))
        notify = Char(self, uuid16("fff1") if self.layout in ("elm", "secure") else "0000ae02" + BASE, svc, ["notify"])
        self.notify_char = notify
        self.add(svc + "/char0011", notify)
        self.add(svc + "/char0013", Char(self, uuid16("fff2") if self.layout in ("elm", "secure") else "0000ae01" + BASE, svc,
                                         ["write-without-response", "write"], self.on_write))

    def on_write4(self, data):
        if self.layout == "silent":
            return
        for ans in self.elm.feed(data):
            self.ch4.notify(ans.encode())

    def on_write(self, data):
        if self.layout == "secure" and not self.paired:
            raise DBusError("org.bluez.Error.NotPermitted", "Write not permitted")
        if self.layout in ("elm", "secure"):
            for ans in self.elm.feed(data):
                self.notify_char.notify(ans.encode())
        else:  # some binary own protocol
            self.notify_char.notify(bytes([0xA5, 0x5A, 0x00, 0x04, 0x01, len(data)]) + b"\x13\x37")

    def objects(self):
        out = {}
        for path, ifs in self.ifaces.items():
            if path == "/":
                continue
            d = {}
            for i in ifs:
                props = {}
                for name, sig in (("UUID", "s"), ("Service", "o"), ("Flags", "as"), ("Address", "s"), ("Name", "s"),
                                  ("Connected", "b"), ("ServicesResolved", "b"), ("Powered", "b"), ("Paired", "b")):
                    if hasattr(type(i), name):
                        try:
                            props[name] = Variant(sig, getattr(i, name))
                        except Exception:
                            pass
                d[i.name] = props
            out[path] = d
        return out


async def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--layout", default="elm", choices=["elm", "xtool", "nochan", "secure", "nus", "silent"])
    ap.add_argument("--name", default="IOS-Vlink")
    args = ap.parse_args()
    bus = await MessageBus().connect()
    World(bus, args.layout, args.name)
    await bus.request_name("org.bluez")
    print("fake: bluez ready", flush=True)
    await asyncio.get_event_loop().create_future()


if __name__ == "__main__":
    asyncio.run(main())
