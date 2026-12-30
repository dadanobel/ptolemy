// SPDX-License-Identifier: GPL-2.0-or-later
import AppKit
import SystemConfiguration
import vmnet

/* Bridged networking: the machine's Ethernet goes straight onto the Mac's own network through vmnet, with its own MAC
 * and address from the network's DHCP server, as a real Mac on the same switch would. vmnet's bridged mode needs root
 * (or Apple's restricted com.apple.vm.networking entitlement, which an ad-hoc signed app cannot have), so a start
 * runs ptolemy-network-helper as root, with the user's password, for that one machine: the helper owns the vmnet
 * interface and serves frames to the engine, which runs as the user, over a Unix socket only that user can open
 * (tools/network-helper.m). It outlives its engine by three minutes, for a restart of the guest (BridgeHelper). */

/// A Mac interface vmnet can bridge to: its BSD name (en0) and the name System Settings shows (Wi-Fi).
struct BridgeInterface {
    let name: String, label: String
}

/// The interfaces vmnet offers for bridging, with their System Settings names.
func bridgeInterfaces() -> [BridgeInterface] {
    var names = [String]()
    if let list = vmnet_copy_shared_interface_list() {
        for i in 0..<xpc_array_get_count(list) {
            if let c = xpc_array_get_string(list, i) { names.append(String(cString: c)) }
        }
    }
    var labels = [String: String]()
    for i in (SCNetworkInterfaceCopyAll() as? [SCNetworkInterface]) ?? [] {
        if let b = SCNetworkInterfaceGetBSDName(i) as String?, let l = SCNetworkInterfaceGetLocalizedDisplayName(i) as String? {
            labels[b] = l
        }
    }
    return names.map { n in BridgeInterface(name: n, label: labels[n].map { "\($0) (\(n))" } ?? n) }
}

/// The interface that carries the Mac's default route now (en0...), if any.
func primaryInterface() -> String? {
    guard let store = SCDynamicStoreCreate(nil, "Ptolemy" as CFString, nil, nil),
        let d = SCDynamicStoreCopyValue(store, "State:/Network/Global/IPv4" as CFString) as? [String: Any]
    else { return nil }
    return d["PrimaryInterface"] as? String
}

/// The interface this machine bridges to: the one chosen in Settings, else the one with the default route.
func bridgeTarget(_ item: Installation) throws -> String {
    let offered = bridgeInterfaces().map { $0.name }
    if let chosen = item.bridgeInterface {
        try check(
            offered.contains(chosen),
            PT("%@ cannot be bridged to now (is it connected?). Choose another interface for Bridged in the machine’s Settings.", chosen))
        return chosen
    }
    if let p = primaryInterface(), offered.contains(p) { return p }
    guard let first = offered.first else { throw InstallError(PT("This Mac has no network interface to bridge to.")) }
    return first
}

/// One machine's network helper, started as root with the user's password; `socket` is what the engine connects to.
/// A helper serves one engine after another and waits 3 minutes after one leaves (tools/network-helper.m): a restarted
/// guest's engine reconnects by itself, and the machine's next start within that time reuses the helper here, with no
/// password asked.
final class BridgeHelper {
    let socket: String, interface: String
    private static let lock = NSLock()
    private static var live = [String: (socket: String, interface: String)]()  // by machine folder
    init(item: Installation, folder: URL, helper: URL) throws {
        try regular(helper)
        interface = try bridgeTarget(item)
        BridgeHelper.lock.lock()
        let known = BridgeHelper.live[folder.path]
        BridgeHelper.lock.unlock()
        if let known, known.interface == interface, FileManager.default.fileExists(atPath: known.socket) {
            socket = known.socket
            return
        }
        let token = UUID().uuidString  // letters, digits and dashes: the helper's --name
        socket = "/private/var/run/ptolemy-net.\(token)/control"
        let log = folder.appendingPathComponent("network.log")
        FileManager.default.createFile(atPath: log.path, contents: nil, attributes: [.posixPermissions: 0o600])  // anew for each helper
        func sh(_ s: String) -> String { "'" + s.replacingOccurrences(of: "'", with: "'\\''") + "'" }
        func applescript(_ s: String) -> String {
            "\"" + s.replacingOccurrences(of: "\\", with: "\\\\").replacingOccurrences(of: "\"", with: "\\\"") + "\""
        }
        // In the background, with no terminal: do shell script returns at once and the helper outlives it.
        let command =
            "\(sh(helper.path)) --uid \(getuid()) --bridge \(sh(interface)) --id \(sh(item.id.uuidString)) --name \(sh(token))"
            + " </dev/null >>\(sh(log.path)) 2>&1 &"
        let prompt = PT("Ptolemy wants to put “%@” on your network through %@ (Bridged).", item.name, interface)
        let source = "do shell script \(applescript(command)) with prompt \(applescript(prompt)) with administrator privileges"
        var failure: NSDictionary?
        let ran: () -> Bool = { NSAppleScript(source: source)?.executeAndReturnError(&failure) != nil }
        let ok = Thread.isMainThread ? ran() : DispatchQueue.main.sync(execute: ran)
        guard ok else {
            if (failure?[NSAppleScript.errorNumber] as? Int) == -128 {
                throw InstallError(
                    PT("Bridged networking needs your password to start. To start without it, choose another Network setting in the machine’s Settings."))
            }
            throw InstallError(
                PT("The network helper could not start: %@", failure?[NSAppleScript.errorMessage] as? String ?? "unknown error"))
        }
        // The helper makes its socket once vmnet has started (a second or two).
        let deadline = Date().addingTimeInterval(20)
        while Date() < deadline {
            if FileManager.default.fileExists(atPath: socket) {
                BridgeHelper.lock.lock()
                BridgeHelper.live[folder.path] = (socket, interface)
                BridgeHelper.lock.unlock()
                return
            }
            let text = (try? String(contentsOf: log, encoding: .utf8)) ?? ""
            if text.contains("network helper stopped") || text.contains("Usage:") || text.contains("is not an interface")
                || text.contains("network helper:") && !text.contains("vmnet ")
            {
                break
            }
            Thread.sleep(forTimeInterval: 0.1)
        }
        let text = ((try? String(contentsOf: log, encoding: .utf8)) ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
        throw InstallError(
            PT("Bridged networking to %@ did not start. %@", interface, text.isEmpty ? PT("The helper said nothing (see network.log).") : text))
    }
}
