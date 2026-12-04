"""Compare install paths and registration tables with the Windows MSI."""

from difflib import unified_diff
import subprocess
import sys


def lines(*args):
    return subprocess.check_output(args, encoding="utf-8").splitlines()


def contents(msi):
    tables = set(lines("msiinfo", "tables", msi))
    data = {"Installed files": sorted(lines("msiextract", "--list", msi))}
    for table in (
        "Registry", "RemoveRegistry", "Component", "CustomAction", "Binary",
        "InstallExecuteSequence", "ServiceInstall", "ServiceControl", "AppSearch",
        "RegLocator", "Class", "ProgId", "TypeLib",
    ):
        data[table] = sorted(lines("msiinfo", "export", msi, table)) if table in tables else []
    actions = {row.split("\t")[0] for row in data["CustomAction"]}
    required = {"RegisterTIP64", "UnregisterTIP64", "RegisterTIPRollback64", "EnableTipProfile"}
    if not data["Installed files"] or not required <= actions:
        raise ValueError(f"{msi}: expected files and TIP custom actions")
    return data


def main(reference, candidate):
    expected, actual = contents(reference), contents(candidate)
    different = False
    for table, rows in expected.items():
        if rows != actual[table]:
            different = True
            print("\n".join(unified_diff(
                rows, actual[table],
                fromfile=f"Windows {table}", tofile=f"xwin {table}", lineterm="",
            )))
        else:
            print(f"{table}: match ({len(rows)} lines)")
    return int(different)


if __name__ == "__main__":
    sys.exit(main(*sys.argv[1:]))
