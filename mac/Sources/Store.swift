// This Mac's identity key and the PCs it trusts, in ~/Library/Application Support/Porthole (readable only by you).
import CryptoKit
import Foundation

struct TrustedPC: Codable {
    let key: String
    var name: String
    var added: Date
}

final class Store {
    static let shared = Store()
    let identity: NoiseXX.Private
    private(set) var trusted: [TrustedPC] = []
    private let folder: URL
    private let lock = NSLock()

    private init() {
        let fm = FileManager.default
        folder = fm.homeDirectoryForCurrentUser.appendingPathComponent("Library/Application Support/Porthole")
        try? fm.createDirectory(at: folder, withIntermediateDirectories: true, attributes: [.posixPermissions: 0o700])
        let file = folder.appendingPathComponent("identity.key")
        if let d = try? Data(contentsOf: file), let k = try? NoiseXX.Private(rawRepresentation: d) {
            identity = k
        } else {
            identity = NoiseXX.Private()
            fm.createFile(
                atPath: file.path, contents: identity.rawRepresentation, attributes: [.posixPermissions: 0o600])
        }
        if let d = try? Data(contentsOf: folder.appendingPathComponent("trusted.json")),
            let t = try? JSONDecoder().decode([TrustedPC].self, from: d)
        {
            trusted = t
        }
    }
    static func hex(_ d: Data) -> String { d.map { String(format: "%02x", $0) }.joined() }
    func trusts(_ key: Data) -> Bool {
        lock.lock()
        defer { lock.unlock() }
        let h = Store.hex(key)
        return trusted.contains { $0.key == h }
    }
    func trust(_ key: Data, name: String) {
        change {
            $0.removeAll { $0.key == Store.hex(key) }
            $0.append(TrustedPC(key: Store.hex(key), name: name, added: Date()))
        }
    }
    func forget(_ key: String) { change { $0.removeAll { $0.key == key } } }
    private func change(_ f: (inout [TrustedPC]) -> Void) {
        lock.lock()
        defer { lock.unlock() }
        f(&trusted)
        if let d = try? JSONEncoder().encode(trusted) {
            let file = folder.appendingPathComponent("trusted.json")
            try? d.write(to: file, options: .atomic)
            try? FileManager.default.setAttributes([.posixPermissions: 0o600], ofItemAtPath: file.path)
        }
    }
}
