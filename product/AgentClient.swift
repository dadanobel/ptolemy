// SPDX-License-Identifier: GPL-2.0-or-later
import Foundation
import Darwin

/* A small client for the Ptolemy Agent Unix socket created by the engine
 * (--agent-socket, or ~/.ptolemy-agent/window.<pid> with --window). It speaks the
 * PTA1 binary protocol from include/pt_agent.h:
 *
 *   Op 0 status:      4-byte magic "PTA1", op=0, n=0, seconds -> text reply
 *   Op 1 command:     argv strings (count + length+bytes each), runs in the guest
 *   Op 2 send file:   host path + guest name, file is copied into the guest
 *   Op 3 clipboard:   UTF-8 text (<= 1 MiB) set on the guest pasteboard
 *   Op 4 export:      guest path + host directory, file comes out of the guest
 *
 * All socket I/O is synchronous with a per-operation timeout. A single client
 * owns the socket for one operation at a time; connect/disconnect per call is
 * simplest and avoids state bugs. The guest agent must be running and enabled
 * ("Enable development access" in the Ptolemy Agent app inside Mac OS X). */

final class AgentClient {
    private let socketPath: String
    private let timeoutSeconds: Int

    init(socketPath: String, timeoutSeconds: Int = 10) {
        self.socketPath = socketPath
        self.timeoutSeconds = max(1, timeoutSeconds)
    }

    private func connect() -> Int32 {
        let sock = Darwin.socket(AF_UNIX, SOCK_STREAM, 0)
        guard sock >= 0 else { return -1 }
        var addr = sockaddr_un()
        addr.sun_family = sa_family_t(AF_UNIX)
        let capacity = MemoryLayout.size(ofValue: addr.sun_path)
        let pathBytes = socketPath.cString(using: .utf8)!
        let count = min(pathBytes.count - 1, capacity - 1)
        withUnsafeMutablePointer(to: &addr.sun_path.0) { ptr in
            for i in 0..<count { ptr[i] = pathBytes[i] }
            ptr[count] = 0
        }
        var timeout = timeval(tv_sec: Int(timeoutSeconds), tv_usec: 0)
        Darwin.setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &timeout, socklen_t(MemoryLayout<timeval>.stride))
        Darwin.setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &timeout, socklen_t(MemoryLayout<timeval>.stride))
        var noSigPipe = 1
        Darwin.setsockopt(sock, SOL_SOCKET, SO_NOSIGPIPE, &noSigPipe, socklen_t(MemoryLayout<Int32>.stride))
        var res: Int32 = -1
        withUnsafePointer(to: &addr) { ptr in
            res = ptr.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                Darwin.connect(sock, $0, socklen_t(MemoryLayout<sockaddr_un>.stride))
            }
        }
        if res < 0 { Darwin.close(sock); return -1 }
        return sock
    }

    private func closeSocket(_ sock: Int32) { if sock >= 0 { Darwin.close(sock) } }

    /* Send a fixed-size header then a body; read back a fixed-size header then a body. */
    private func transact(op: UInt32, body: [UInt8], seconds: Int) -> (kind: UInt32, status: UInt32, data: [UInt8])? {
        let sock = connect()
        guard sock >= 0 else { return nil }
        defer { closeSocket(sock) }

        var h = [UInt8](repeating: 0, count: 16)
        h[0] = 0x50; h[1] = 0x54; h[2] = 0x41; h[3] = 0x31 // "PTA1"
        h[4] = UInt8((op >> 24) & 0xff); h[5] = UInt8((op >> 16) & 0xff)
        h[6] = UInt8((op >> 8) & 0xff);  h[7] = UInt8(op & 0xff)
        h[8] = UInt8((body.count >> 24) & 0xff); h[9] = UInt8((body.count >> 16) & 0xff)
        h[10] = UInt8((body.count >> 8) & 0xff); h[11] = UInt8(body.count & 0xff)
        h[12] = UInt8((seconds >> 24) & 0xff); h[13] = UInt8((seconds >> 16) & 0xff)
        h[14] = UInt8((seconds >> 8) & 0xff);  h[15] = UInt8(seconds & 0xff)

        var sent = 0
        let hCount = h.count
        h.withUnsafeBufferPointer { ptr in
            let base = ptr.baseAddress!
            while sent < hCount {
                let k = Darwin.write(sock, base.advanced(by: sent), hCount - sent)
                if k <= 0 { break }
                sent += k
            }
        }
        guard sent == hCount else { return nil }
        if !body.isEmpty {
            var bSent = 0
            let bodyCount = body.count
            body.withUnsafeBufferPointer { ptr in
                let base = ptr.baseAddress!
                while bSent < bodyCount {
                    let k = Darwin.write(sock, base.advanced(by: bSent), bodyCount - bSent)
                    if k <= 0 { break }
                    bSent += k
                }
            }
            guard bSent == bodyCount else { return nil }
        }

        var rh = [UInt8](repeating: 0, count: 16)
        var rGot = 0
        let rhCount = rh.count
        rh.withUnsafeMutableBufferPointer { ptr in
            let base = ptr.baseAddress!
            while rGot < rhCount {
                let k = Darwin.read(sock, base.advanced(by: rGot), rhCount - rGot)
                if k <= 0 { break }
                rGot += k
            }
        }
        guard rGot == rhCount else { return nil }
        guard rh[0] == 0x50 && rh[1] == 0x54 && rh[2] == 0x41 && rh[3] == 0x31 else { return nil }
        let rKind = UInt32(rh[4]) << 24 | UInt32(rh[5]) << 16 | UInt32(rh[6]) << 8 | UInt32(rh[7])
        let rStatus = UInt32(rh[8]) << 24 | UInt32(rh[9]) << 16 | UInt32(rh[10]) << 8 | UInt32(rh[11])
        let rN = Int(UInt32(rh[12]) << 24 | UInt32(rh[13]) << 16 | UInt32(rh[14]) << 8 | UInt32(rh[15]))

        var rData = [UInt8](repeating: 0, count: rN)
        var dGot = 0
        let rDataCount = rData.count
        rData.withUnsafeMutableBufferPointer { ptr in
            let base = ptr.baseAddress!
            while dGot < rDataCount {
                let k = Darwin.read(sock, base.advanced(by: dGot), rDataCount - dGot)
                if k <= 0 { break }
                dGot += k
            }
        }
        guard dGot == rDataCount else { return nil }
        return (rKind, rStatus, rData)
    }

    /* Op 0: ask the agent if it is alive and what it is doing. Returns the status text. */
    func status() -> String? {
        guard let r = transact(op: 0, body: [], seconds: timeoutSeconds) else { return nil }
        guard r.kind == 1, r.status == 0 else { return nil }
        return String(data: Data(r.data), encoding: .utf8)
    }

    /* Op 1: run a command in the guest as the logged-in user. argv[0] must be an absolute path.
     * Returns (output, exitStatus) or nil on protocol failure. */
    func command(argv: [String], seconds: Int = 10) -> (output: String, exitStatus: Int)? {
        guard !argv.isEmpty else { return nil }
        var body = [UInt8]()
        body.reserveCapacity(4096)
        var countBuf = [UInt8](repeating: 0, count: 4)
        countBuf[3] = UInt8(argv.count & 0xff)
        countBuf[2] = UInt8((argv.count >> 8) & 0xff)
        countBuf[1] = UInt8((argv.count >> 16) & 0xff)
        countBuf[0] = UInt8((argv.count >> 24) & 0xff)
        body.append(contentsOf: countBuf)
        for arg in argv {
            let bytes = [UInt8](arg.utf8)
            guard bytes.count <= 0xffff_ffff, !bytes.contains(0) else { return nil }
            var lenBuf = [UInt8](repeating: 0, count: 4)
            lenBuf[3] = UInt8(bytes.count & 0xff)
            lenBuf[2] = UInt8((bytes.count >> 8) & 0xff)
            lenBuf[1] = UInt8((bytes.count >> 16) & 0xff)
            lenBuf[0] = UInt8((bytes.count >> 24) & 0xff)
            body.append(contentsOf: lenBuf)
            body.append(contentsOf: bytes)
        }
        guard let r = transact(op: 1, body: body, seconds: max(1, seconds)) else { return nil }
        guard r.kind == 0 || r.kind == 3 else { return nil } // 0 = done, 3 = truncated
        let output = String(data: Data(r.data), encoding: .utf8) ?? ""
        return (output, Int(r.status))
    }

    /* Op 2: send a host file into the guest. hostPath is read on the Mac; the guest
     * publishes it as guestName (no slashes) on its Desktop. Returns true on success. */
    func sendFile(hostPath: String, guestName: String, seconds: Int = 60) -> Bool {
        let hostBytes = [UInt8](hostPath.utf8)
        let nameBytes = [UInt8](guestName.utf8)
        guard !hostBytes.isEmpty, hostPath.hasPrefix("/"),
              !nameBytes.isEmpty, guestName.count <= 255, !nameBytes.contains(0),
              !nameBytes.contains(UInt8(ascii: "/")), nameBytes.first != UInt8(ascii: "."),
              hostBytes.count <= 4096 else { return false }
        var body = [UInt8]()
        var pnBuf = [UInt8](repeating: 0, count: 4)
        pnBuf[3] = UInt8(hostBytes.count & 0xff); pnBuf[2] = UInt8((hostBytes.count >> 8) & 0xff)
        pnBuf[1] = UInt8((hostBytes.count >> 16) & 0xff); pnBuf[0] = UInt8((hostBytes.count >> 24) & 0xff)
        body.append(contentsOf: pnBuf)
        body.append(contentsOf: hostBytes)
        var nnBuf = [UInt8](repeating: 0, count: 4)
        nnBuf[3] = UInt8(nameBytes.count & 0xff); nnBuf[2] = UInt8((nameBytes.count >> 8) & 0xff)
        nnBuf[1] = UInt8((nameBytes.count >> 16) & 0xff); nnBuf[0] = UInt8((nameBytes.count >> 24) & 0xff)
        body.append(contentsOf: nnBuf)
        body.append(contentsOf: nameBytes)
        guard let r = transact(op: 2, body: body, seconds: seconds) else { return false }
        return r.kind == 2 && r.status == 1
    }

    /* Op 3: set the guest pasteboard to UTF-8 text (<= 1 MiB). Returns true on success. */
    func clipboard(text: String, seconds: Int = 10) -> Bool {
        let bytes = [UInt8](text.utf8)
        guard !bytes.isEmpty, bytes.count <= (1024 * 1024) else { return false }
        var body = [UInt8]()
        body.reserveCapacity(bytes.count)
        var lenBuf = [UInt8](repeating: 0, count: 4)
        lenBuf[3] = UInt8(bytes.count & 0xff); lenBuf[2] = UInt8((bytes.count >> 8) & 0xff)
        lenBuf[1] = UInt8((bytes.count >> 16) & 0xff); lenBuf[0] = UInt8((bytes.count >> 24) & 0xff)
        body.append(contentsOf: lenBuf)
        body.append(contentsOf: bytes)
        guard let r = transact(op: 3, body: body, seconds: seconds) else { return false }
        return r.kind == 2 && r.status == 1
    }

    /* Op 4: export a file from the guest to a host directory.
     * guestPath must be absolute inside the guest; hostDirectory must exist and be owned.
     * Returns true when the file is published. */
    func getFile(guestPath: String, hostDirectory: String, seconds: Int = 60) -> Bool {
        let gBytes = [UInt8](guestPath.utf8)
        let hBytes = [UInt8](hostDirectory.utf8)
        guard !gBytes.isEmpty, guestPath.hasPrefix("/"),
              !hBytes.isEmpty, hostDirectory.hasPrefix("/"),
              gBytes.count <= 4096, hBytes.count <= 4096,
              !gBytes.contains(0), !hBytes.contains(0) else { return false }
        var body = [UInt8]()
        body.reserveCapacity(gBytes.count + hBytes.count + 8)
        var dnBuf = [UInt8](repeating: 0, count: 4)
        dnBuf[3] = UInt8(hBytes.count & 0xff); dnBuf[2] = UInt8((hBytes.count >> 8) & 0xff)
        dnBuf[1] = UInt8((hBytes.count >> 16) & 0xff); dnBuf[0] = UInt8((hBytes.count >> 24) & 0xff)
        body.append(contentsOf: dnBuf)
        body.append(contentsOf: hBytes)
        var gnBuf = [UInt8](repeating: 0, count: 4)
        gnBuf[3] = UInt8(gBytes.count & 0xff); gnBuf[2] = UInt8((gBytes.count >> 8) & 0xff)
        gnBuf[1] = UInt8((gBytes.count >> 16) & 0xff); gnBuf[0] = UInt8((gBytes.count >> 24) & 0xff)
        body.append(contentsOf: gnBuf)
        body.append(contentsOf: gBytes)
        guard let r = transact(op: 4, body: body, seconds: seconds) else { return false }
        return r.kind == 0 && r.status == 0
    }
}
