"""Run from the repository root with Python 3.11 after build.py --plugin CashShopCustomization."""
import hashlib
import json
import re
import struct
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, "rodecomp/scripts/exe")
import build_exe

tests = Path(__file__).resolve().parent
build = Path("build")
name = tests.parent.name


class Image:
    def __init__(self, path):
        self.data = path.read_bytes()
        pe = self.u32(60)
        assert self.data[pe:pe + 4] == b"PE\0\0" and self.u16(pe + 4) == 332
        self.optional = pe + 24
        self.base = self.u32(self.optional + 28)
        self.sections = {}
        start = self.optional + self.u16(pe + 20)
        for pos in range(start, start + self.u16(pe + 6) * 40, 40):
            key, size, address, raw, offset = struct.unpack_from("<8sIIII", self.data, pos)
            self.sections[key.rstrip(b"\0")] = (address, size, offset, raw)

    def u16(self, pos):
        return struct.unpack_from("<H", self.data, pos)[0]

    def u32(self, pos):
        return struct.unpack_from("<I", self.data, pos)[0]

    def offset(self, rva):
        for address, size, offset, raw in self.sections.values():
            if address <= rva < address + raw:
                return offset + rva - address
        raise ValueError(hex(rva))

    def section(self, key):
        _, _, pos, size = self.sections[key]
        return self.data[pos:pos + size]

    def constant_data(self):
        buf = bytearray(self.data)
        for index in (0, 6):  # linker exports and debugging information
            entry = self.optional + 96 + index * 8
            if not self.u32(entry):
                continue
            start, length = self.offset(self.u32(entry)), self.u32(entry + 4)
            if index == 6:
                for pos in range(start, start + length, 28):
                    if self.u32(pos + 12) == 2:
                        offset, size = self.u32(pos + 24), self.u32(pos + 16)
                        buf[offset:offset + size] = bytes(size)
            buf[start:start + length] = bytes(length)
        _, _, pos, size = self.sections[b".rdata"]
        return buf[pos:pos + size]

    def string(self, rva):
        pos = self.offset(rva)
        return self.data[pos:self.data.index(0, pos)].decode("ascii")

    def exports(self):
        pos = self.offset(self.u32(self.optional + 96))
        functions, names, ordinals = [self.offset(self.u32(pos + n)) for n in (28, 32, 36)]
        return {self.string(self.u32(names + 4 * i)): self.base + self.u32(functions + 4 * self.u16(ordinals + 2 * i))
                for i in range(self.u32(pos + 24))}

    def game_imports(self):
        pos = self.offset(self.u32(self.optional + 96 + 13 * 8))
        while self.u32(pos):
            if self.string(self.u32(pos + 4)).lower() == "ragexe.exe":
                table = self.offset(self.u32(pos + 16))
                while self.u32(table):
                    yield self.string(self.u32(table) + 2)
                    table += 4
                return
            pos += 32


def verify(client):
    exe = Image(client / "Ragexe.exe")
    local = Image(build / "exe/Ragexe.exe")
    dll = Image(build / "plugins" / (name + ".dll"))
    assert "RoPlugin_Init" in dll.exports()
    for installed, built in [(exe, local), (Image(client / "RoPluginHost.dll"), Image(build / "RoPluginHost.dll"))]:
        assert installed.sections == built.sections and installed.base == built.base
        assert installed.section(b".text") == built.section(b".text")
        assert installed.constant_data() == built.constant_data()
        print("Identical .text", hashlib.sha256(installed.section(b".text")).hexdigest())
        def normalized(image):
            return re.sub(rb"\?A0x[0-9a-f]{8}", b"?A0x", image.section(b".data"))
        assert normalized(installed) == normalized(built)
    symbols, generated = exe.exports(), local.exports()
    imports = list(dll.game_imports())
    assert imports
    lock = (tests.parent / "relsig.lock").read_text(encoding="utf-8")
    locked = [line.split()[0] for line in lock.splitlines() if line.startswith("?")]
    assert locked
    for symbol in set(imports + locked):
        assert symbols[symbol] == generated[symbol], symbol
    for symbol in symbols.keys() ^ generated.keys():
        assert "_Closure_wrapper_" in symbol
    for symbol in symbols.keys() & generated.keys():
        assert symbols[symbol] == generated[symbol]
    print(len(imports), "delay imports and", len(locked), "locked functions verified")
    hooks = []
    for key in ("OnCreate@UICashShopWnd", "SendMsg@UICashShopWnd", "Paint@UICashShopWnd",
                "Paint@UIBmpRadioBtn", "Synchronize@UIEditCtrl"):
        address, = [v for k, v in symbols.items() if k.startswith("?" + key + "@@")]
        assert list(symbols.values()).count(address) == 1
        hooks.append(hex(address))
    return imports, hooks


def main():
    client, db, bmp = map(Path, sys.argv[1:])
    imports, hooks = verify(client)
    tc = build_exe.find_toolchain(offer_install=False)
    config = json.loads((build_exe.ROOT / "data/compile.json").read_text(encoding="utf-8"))
    tc.env["INCLUDE"] = tc.expand(config["env"]["INCLUDE"])
    tc.env["LIB"] = tc.lib_env()

    def compile_test(stem, *extra):
        target = build / (stem + ".exe")
        subprocess.run([tc.bin / "cl.exe", "/nologo", "/std:c++17", "/EHsc", "/W4", "/IPlugins/SDK",
                        f"/Fo:build/{stem}.obj", f"/Fe:{target}", tests / (stem + ".cpp"), *extra],
                       env=tc.env, check=True)
        return target

    subprocess.run([compile_test("Filters", "shlwapi.lib"), db, bmp], check=True)
    definitions = build / "Startup.def"
    definitions.write_text("EXPORTS\n" + "".join(f"  {symbol}=?GameCall@@YAXXZ\n" for symbol in imports), encoding="ascii")
    startup = compile_test("Startup", "/link", f"/def:{definitions}")
    assert set(imports) == set(Image(startup).exports())
    subprocess.run([startup, *hooks], check=True)


if __name__ == "__main__":
    main()
