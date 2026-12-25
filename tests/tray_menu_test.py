#!/usr/bin/env python3
"""Regression test for the clarit-ui StatusNotifierItem + dbusmenu export.

Runs clarit-ui on a private session bus (dbus-run-session) and exercises the
tray interfaces over GDBus: properties, GetLayout (verifying each child is
wrapped in exactly one variant, as com.canonical.dbusmenu requires),
GetGroupProperties (subset, property filter, empty-id listing, unknown ids),
AboutToShow, and Event("clicked"). The process must stay alive throughout.

Requires an X display (DISPLAY) because clarit-ui is a GTK4 application; the
session bus is always private so the user's desktop session is untouched.

Usage: python3 tests/tray_menu_test.py [path/to/clarit-ui]
Exit code 0 = all checks passed; 77 = skipped (no DISPLAY); 1 = failure.
"""
import os
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_UI = os.path.join(ROOT, "build", "clarit-ui")
DEST = "com.clarit.App"
ITEM_PATH = "/StatusNotifierItem"
MENU_PATH = "/StatusNotifierItem/Menu"


def run_inner(ui_bin: str) -> int:
    import gi

    gi.require_version("Gio", "2.0")
    from gi.repository import Gio, GLib

    tmp = tempfile.mkdtemp(prefix="clarit-tray-test-")
    log_path = os.path.join(tmp, "ui.log")
    env = os.environ.copy()
    env.update(
        {
            "XDG_CONFIG_HOME": os.path.join(tmp, "config"),
            "XDG_STATE_HOME": os.path.join(tmp, "state"),
            "LUCID_DEBUG": "1",
            "GDK_BACKEND": env.get("GDK_BACKEND", "x11"),
        }
    )
    log = open(log_path, "wb")
    proc = subprocess.Popen(
        [ui_bin],
        env=env,
        stdout=log,
        stderr=subprocess.STDOUT,
        start_new_session=True,
    )
    checks = []
    failures = []

    def check(name, cond, detail=""):
        if cond:
            checks.append(name)
            print(f"PASS {name}")
        else:
            failures.append((name, detail))
            print(f"FAIL {name} {detail}")

    def teardown():
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=3)
        log.close()

    try:
        bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)

        def call(iface, method, params=None, timeout=3000, path=MENU_PATH):
            return bus.call_sync(
                DEST,
                path,
                iface,
                method,
                params,
                None,
                Gio.DBusCallFlags.NONE,
                timeout,
                None,
            )

        # Wait for the application bus name and the tray object.
        ready = False
        deadline = time.time() + 12
        while time.time() < deadline:
            if proc.poll() is not None:
                break
            try:
                r = call(
                    "org.freedesktop.DBus.Properties",
                    "Get",
                    GLib.Variant("(ss)", ("org.kde.StatusNotifierItem", "Id")),
                    timeout=800,
                    path=ITEM_PATH,
                )
                if r.unpack()[0] == "clarit-ui":
                    ready = True
                    break
            except GLib.Error:
                pass
            time.sleep(0.15)
        check("tray item appears on private session bus", ready)
        if not ready:
            tail = ""
            try:
                log.flush()
                tail = open(log_path, encoding="utf-8", errors="replace").read()[-800:]
            except OSError:
                pass
            print(tail)
            return 1

        props = call(
            "org.freedesktop.DBus.Properties",
            "GetAll",
            GLib.Variant("(s)", ("org.kde.StatusNotifierItem",)),
            path=ITEM_PATH,
        ).unpack()[0]
        check("SNI Id", props.get("Id") == "clarit-ui", str(props.get("Id")))
        check("SNI Title", props.get("Title") == "Clarit", str(props.get("Title")))
        check("SNI IconName", props.get("IconName") == "com.clarit.App", str(props.get("IconName")))
        check("SNI Category", props.get("Category") == "ApplicationStatus", str(props.get("Category")))
        check("SNI Menu path", props.get("Menu") == MENU_PATH, str(props.get("Menu")))

        # GetLayout structure and item table.
        rev, layout = call(
            "com.canonical.dbusmenu",
            "GetLayout",
            GLib.Variant("(uias)", (0, -1, [])),
        ).unpack()
        check("GetLayout revision is uint32", isinstance(rev, int) and rev >= 0, str(rev))
        check("GetLayout root id", layout[0] == 0, str(layout[0]))
        items = {}
        nesting_ok = True

        def walk(node):
            nonlocal nesting_ok
            nid, nprops, kids = node
            items[nid] = nprops
            for kid in kids:
                if not kid or not isinstance(kid[0], int):
                    nesting_ok = False
                    continue
                walk(kid)

        walk(layout)
        check("GetLayout children are single-wrapped variants", nesting_ok)
        labels = {i: p.get("label", "") for i, p in items.items()}
        for expected_id, expected_label in [
            (1, "Open panel"),
            (6, "Enhance Browser Video"),
            (7, "Quality"),
            (9, "Launch at Login"),
            (10, "Open Test Lab\u2026"),
            (12, "Clarit 1.0.2"),
            (14, "Quit Clarit"),
        ]:
            check(
                f"GetLayout item {expected_id} label",
                labels.get(expected_id) == expected_label,
                repr(labels.get(expected_id)),
            )
        check(
            "GetLayout quality presets",
            [labels.get(71), labels.get(72), labels.get(73), labels.get(74)]
            == ["Clean", "Subtle", "Standard", "Strong"],
        )
        check(
            "GetLayout quality preset selection",
            [items[71].get("toggle-state"), items[73].get("toggle-state")] == [0, 1],
            str([items[71].get("toggle-state"), items[73].get("toggle-state")]),
        )

        # Raw variant nesting check on the wire: each av child is one variant
        # wrapping a (ia{sv}av) node, never a variant of a variant.
        raw = call(
            "com.canonical.dbusmenu",
            "GetLayout",
            GLib.Variant("(uias)", (0, -1, [])),
        )
        raw_root = raw.get_child_value(1).get_variant()
        raw_kids = raw_root.get_child_value(2)
        one_layer = True
        for i in range(raw_kids.n_children()):
            child = raw_kids.get_child_value(i)
            if child.get_type_string() != "v":
                one_layer = False
                break
            inner = child.get_variant()
            if inner.get_type_string() != "(ia{sv}av)":
                one_layer = False
                break
        check("GetLayout wire format is (ia{sv}av) inside one variant", one_layer)

        # GetGroupProperties.
        gp = call(
            "com.canonical.dbusmenu",
            "GetGroupProperties",
            GLib.Variant("(auas)", ([0, 1, 7, 71, 72, 74, 999], [])),
        ).unpack()[0]
        got_ids = [i for i, _ in gp]
        check(
            "GetGroupProperties subset ids",
            got_ids == [0, 1, 7, 71, 72, 74],
            str(got_ids),
        )
        got = dict(gp)
        check("GetGroupProperties item 1 label", got[1].get("label") == "Open panel")
        check(
            "GetGroupProperties item 6 toggle state",
            call(
                "com.canonical.dbusmenu",
                "GetGroupProperties",
                GLib.Variant("(auas)", ([6], ["toggle-state"])),
            ).unpack()[0][0][1]
            == {"toggle-state": 1},
        )
        filtered = call(
            "com.canonical.dbusmenu",
            "GetGroupProperties",
            GLib.Variant("(auas)", ([6], ["label"])),
        ).unpack()[0]
        check(
            "GetGroupProperties property filter",
            filtered == [(6, {"label": "Enhance Browser Video"})],
            str(filtered),
        )
        all_props = call(
            "com.canonical.dbusmenu",
            "GetGroupProperties",
            GLib.Variant("(auas)", ([], ["label"])),
        ).unpack()[0]
        check(
            "GetGroupProperties empty ids lists all items",
            len(all_props) == len(items) and dict(all_props)[12].get("label") == "Clarit 1.0.2",
            f"{len(all_props)} vs {len(items)}",
        )
        unknown = call(
            "com.canonical.dbusmenu",
            "GetGroupProperties",
            GLib.Variant("(auas)", ([999], [])),
        ).unpack()[0]
        check("GetGroupProperties unknown id ignored", unknown == [], str(unknown))

        # AboutToShow / Event round-trips.
        check(
            "AboutToShow returns boolean",
            call(
                "com.canonical.dbusmenu",
                "AboutToShow",
                GLib.Variant("(u)", (0,)),
            ).unpack()
            == (False,),
        )
        call(
            "com.canonical.dbusmenu",
            "Event",
            GLib.Variant("(usvu)", (1, "clicked", GLib.Variant("(i)", (0,)), 0)),
        )
        time.sleep(0.3)
        check("process alive after Event(Open panel)", proc.poll() is None)
        call(
            "com.canonical.dbusmenu",
            "Event",
            GLib.Variant("(usvu)", (999, "clicked", GLib.Variant("(i)", (0,)), 0)),
        )
        time.sleep(0.2)
        check("process alive after unknown Event", proc.poll() is None)

        # Menu revision property is readable.
        menu_props = call(
            "org.freedesktop.DBus.Properties",
            "GetAll",
            GLib.Variant("(s)", ("com.canonical.dbusmenu",)),
        ).unpack()[0]
        check(
            "menu properties present",
            menu_props.get("TextDirection") == "ltr"
            and menu_props.get("Version") == 3
            and isinstance(menu_props.get("Revision"), int),
            str(menu_props),
        )

        # Quit through the tray menu exits cleanly.
        call(
            "com.canonical.dbusmenu",
            "Event",
            GLib.Variant("(usvu)", (14, "clicked", GLib.Variant("(i)", (0,)), 0)),
        )
        try:
            rc = proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            rc = None
        check("Quit menu item exits cleanly", rc == 0, f"rc={rc}")

        log.flush()
        log_text = open(log_path, encoding="utf-8", errors="replace").read()
        check(
            "no GLib criticals or assertion failures in UI log",
            "CRITICAL" not in log_text and "assertion" not in log_text.lower(),
            log_text[-500:],
        )
    finally:
        teardown()

    print(f"tray menu regression: {len(checks)}/{len(checks) + len(failures)} checks PASS")
    return 0 if not failures else 1


def main() -> int:
    if "--inner" in sys.argv:
        args = [a for a in sys.argv[1:] if a != "--inner"]
        ui_bin = args[0] if args else os.environ.get("CLARIT_UI_BIN", DEFAULT_UI)
        if not os.path.exists(ui_bin):
            print(f"clarit-ui binary not found: {ui_bin}")
            return 1
        return run_inner(ui_bin)

    if not os.environ.get("DISPLAY"):
        print("SKIP: no DISPLAY; clarit-ui needs an X display to run this test")
        return 77

    ui_bin = sys.argv[1] if len(sys.argv) > 1 else os.environ.get("CLARIT_UI_BIN", DEFAULT_UI)
    if not os.path.exists(ui_bin):
        print(f"clarit-ui binary not found: {ui_bin}")
        return 1
    if shutil.which("dbus-run-session") is None:
        print("SKIP: dbus-run-session not available")
        return 77
    cmd = [
        "dbus-run-session",
        "--",
        sys.executable,
        os.path.abspath(__file__),
        "--inner",
        ui_bin,
    ]
    return subprocess.call(cmd)


if __name__ == "__main__":
    sys.exit(main())
