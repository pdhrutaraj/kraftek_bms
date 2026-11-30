
#!/usr/bin/env python3

from pathlib import Path
from datetime import datetime
import sys

SOURCE = Path("src/view/MainWindow.cpp")


def replace_exactly_once(source, old, new, description):
    count = source.count(old)

    if count != 1:
        raise RuntimeError(
            f"{description}: expected exactly 1 match, found {count}. "
            "No source changes have been written."
        )

    return source.replace(old, new, 1)


def main():
    if not SOURCE.is_file():
        print(f"ERROR: Source file not found: {SOURCE}")
        return 1

    source = SOURCE.read_text(encoding="utf-8")

    helper = r'''
namespace {

void openRs485PortOrThrow(
    QSerialPort &serial,
    QIODevice::OpenMode mode,
    const QString &portName)
{
    if (!serial.open(mode)) {
        const QString message =
            QStringLiteral("Cannot open serial port %1: %2")
                .arg(portName, serial.errorString());

        throw std::runtime_error(message.toStdString());
    }
}

} // namespace

'''

    # Idempotency check: do not apply the patch twice.
    if "openRs485PortOrThrow" in source:
        print("ERROR: RS-485 exception helper already exists.")
        print("No changes made.")
        return 1

    updated = source

    # 1. Add required standard-library includes.
    include_anchor = "#include <QSerialPort>\n"

    if updated.count(include_anchor) != 1:
        raise RuntimeError(
            "Could not uniquely locate #include <QSerialPort>."
        )

    include_additions = (
        "#include <stdexcept>\n"
        "#include <exception>\n"
    )

    updated = updated.replace(
        include_anchor,
        include_anchor + include_additions,
        1
    )

    # 2. Insert the helper after the include block.
    # Locate the first MainWindow method definition.
    method_anchor = "MainWindow::~MainWindow()\n"

    if updated.count(method_anchor) != 1:
        raise RuntimeError(
            "Could not uniquely locate MainWindow destructor."
        )

    updated = updated.replace(
        method_anchor,
        helper + method_anchor,
        1
    )

    # 3. Patch the receive-only listener.
    listener_old = '''            QString openError;

            if (!serial.open(QIODevice::ReadOnly)) {

                openError =
                    QStringLiteral("Cannot open %1: %2")
                        .arg(portName, serial.errorString());

            } else {
'''

    listener_new = '''            QString openError;

            try {
                openRs485PortOrThrow(
                    serial,
                    QIODevice::ReadOnly,
                    portName);

            } catch (const std::exception &e) {

                openError = QString::fromLocal8Bit(e.what());

            } catch (...) {

                openError = QStringLiteral(
                    "Unknown exception while opening RS-485 serial port.");
            }

            if (openError.isEmpty()) {
'''

    updated = replace_exactly_once(
        updated,
        listener_old,
        listener_new,
        "Listener open handling"
    )

    # 4. Patch temperature and cell-voltage worker opens.
    transaction_old = '''        if (!serial.open(QIODevice::ReadWrite)) {
            error = "Could not open serial port: " + serial.errorString();
        } else {
'''

    transaction_new = '''        try {
            openRs485PortOrThrow(
                serial,
                QIODevice::ReadWrite,
                portName);

        } catch (const std::exception &e) {

            error = QString::fromLocal8Bit(e.what());

        } catch (...) {

            error = QStringLiteral(
                "Unknown exception while opening RS-485 serial port.");
        }

        if (error.isEmpty()) {
'''

    transaction_count = updated.count(transaction_old)

    if transaction_count != 2:
        raise RuntimeError(
            "Temperature/cell-voltage open handling: "
            f"expected 2 matches, found {transaction_count}. "
            "No source changes have been written."
        )

    updated = updated.replace(
        transaction_old,
        transaction_new
    )

    # 5. Verify all three call sites and helper.
    expected = {
        "helper": 1,
        "listener": 1,
        "read-write workers": 2,
    }

    actual = {
        "helper": updated.count("void openRs485PortOrThrow("),
        "listener": updated.count(
            "openRs485PortOrThrow(\n"
            "                    serial,\n"
            "                    QIODevice::ReadOnly"
        ),
        "read-write workers": updated.count(
            "openRs485PortOrThrow(\n"
            "                serial,\n"
            "                QIODevice::ReadWrite"
        ),
    }

    if actual != expected:
        raise RuntimeError(
            f"Post-patch verification failed: {actual}"
        )

    # 6. Create backup before writing.
    timestamp = datetime.now().strftime("%Y%m%d_%H%M%S")
    backup = SOURCE.with_name(
        SOURCE.name + f".backup_{timestamp}"
    )

    backup.write_text(source, encoding="utf-8")

    try:
        SOURCE.write_text(updated, encoding="utf-8")
    except Exception:
        SOURCE.write_text(source, encoding="utf-8")
        raise

    print()
    print("RS-485 exception patch applied successfully.")
    print(f"Source : {SOURCE}")
    print(f"Backup : {backup}")
    print()
    print("Verified patch locations:")
    print("  - Receive-only listener: 1")
    print("  - Temperature worker:    1")
    print("  - Cell-voltage worker:   1")
    print()
    print("All serial open exceptions are caught inside their workers.")
    print("No live current-monitor worker was added by this patch.")

    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:
        print(f"\nPATCH FAILED: {exc}")
        print("Source file was not intentionally modified.")
        sys.exit(1)

