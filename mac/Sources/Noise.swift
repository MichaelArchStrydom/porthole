// Noise_XX_25519_AESGCM_SHA256 using Apple's CryptoKit. Must match core/noise.cpp; tests/noise_vectors.txt checks
// both.
import CryptoKit
import Foundation

struct PortholeError: Error, CustomStringConvertible {
    let text: String
    init(_ text: String) { self.text = text }
    var description: String { text }
}

func sha256(_ d: Data) -> Data { Data(SHA256.hash(data: d)) }
func hmac(_ key: Data, _ d: Data) -> Data {
    Data(HMAC<SHA256>.authenticationCode(for: d, using: SymmetricKey(data: key)))
}
func randomData(_ n: Int) -> Data { SymmetricKey(size: SymmetricKeySize(bitCount: n * 8)).withUnsafeBytes { Data($0) } }

struct CipherState {
    var key: SymmetricKey?
    var n: UInt64 = 0

    private mutating func nextNonce() throws -> AES.GCM.Nonce {
        if n == UInt64.max { throw PortholeError("nonce exhausted") }
        var b = Data(count: 4)
        for i in 0..<8 { b.append(UInt8(truncatingIfNeeded: n >> UInt64(56 - 8 * i))) }
        n += 1
        return try AES.GCM.Nonce(data: b)
    }
    mutating func seal(_ plain: Data, ad: Data = Data()) throws -> Data {
        guard let key = key else { return plain }
        let box = try AES.GCM.seal(plain, using: key, nonce: try nextNonce(), authenticating: ad)
        return box.ciphertext + box.tag
    }
    mutating func open(_ sealed: Data, ad: Data = Data()) throws -> Data {
        guard let key = key else { return sealed }
        if sealed.count < 16 { throw PortholeError("ciphertext too short") }
        let box = try AES.GCM.SealedBox(
            nonce: try nextNonce(), ciphertext: Data(sealed.dropLast(16)), tag: Data(sealed.suffix(16)))
        return try AES.GCM.open(box, using: key, authenticating: ad)
    }
}

final class NoiseXX {
    typealias Private = Curve25519.KeyAgreement.PrivateKey
    typealias Public = Curve25519.KeyAgreement.PublicKey

    private let initiator: Bool
    private let s: Private
    private var e: Private?
    private var rs = Data(), re = Data()
    private var ck: Data
    private(set) var hash: Data
    private var cs = CipherState()
    private var step = 0
    private(set) var sendCipher = CipherState()
    private(set) var recvCipher = CipherState()

    var done: Bool { step == 3 }
    var remoteStatic: Data { rs }

    // fixedEphemeral: test vectors only
    init(initiator: Bool, staticKey: Private, prologue: String, fixedEphemeral: Private? = nil) {
        self.initiator = initiator
        s = staticKey
        e = fixedEphemeral
        var name = Data("Noise_XX_25519_AESGCM_SHA256".utf8)
        name.append(Data(count: 32 - name.count))
        ck = name
        hash = sha256(name + Data(prologue.utf8))
    }

    private func mixHash(_ d: Data) { hash = sha256(hash + d) }
    private static func hkdf2(_ ck: Data, _ ikm: Data) -> (Data, Data) {
        let t = hmac(ck, ikm)
        let a = hmac(t, Data([1]))
        return (a, hmac(t, a + Data([2])))
    }
    private func mixKey(_ ikm: Data) {
        let (a, b) = NoiseXX.hkdf2(ck, ikm)
        ck = a
        cs = CipherState(key: SymmetricKey(data: b), n: 0)
    }
    private func dh(_ mine: Private, _ theirs: Data) throws -> Data {
        let shared = try mine.sharedSecretFromKeyAgreement(with: try Public(rawRepresentation: theirs))
        let d = shared.withUnsafeBytes { Data($0) }
        if d.allSatisfy({ $0 == 0 }) { throw PortholeError("rejected a weak public key") }
        return d
    }
    private func encryptAndHash(_ p: Data) throws -> Data {
        let c = try cs.seal(p, ad: hash)
        mixHash(c)
        return c
    }
    private func decryptAndHash(_ c: Data) throws -> Data {
        let p = try cs.open(c, ad: hash)
        mixHash(c)
        return p
    }
    private func finishStep() {
        step += 1
        guard step == 3 else { return }
        let (a, b) = NoiseXX.hkdf2(ck, Data())
        let toResponder = CipherState(key: SymmetricKey(data: a), n: 0),
            toInitiator = CipherState(key: SymmetricKey(data: b), n: 0)
        sendCipher = initiator ? toResponder : toInitiator
        recvCipher = initiator ? toInitiator : toResponder
    }

    //  -> e          <- e, ee, s, es          -> s, se
    func write(_ payload: Data = Data()) throws -> Data {
        guard step < 3, (step % 2 == 0) == initiator else { throw PortholeError("handshake out of order") }
        var out = Data()
        if step < 2 {
            let mine = e ?? Private()
            e = mine
            let pub = mine.publicKey.rawRepresentation
            out.append(pub)
            mixHash(pub)
            if step == 1 {
                mixKey(try dh(mine, re))
                out.append(try encryptAndHash(s.publicKey.rawRepresentation))
                mixKey(try dh(s, re))
            }
        } else {
            out.append(try encryptAndHash(s.publicKey.rawRepresentation))
            mixKey(try dh(s, re))
        }
        out.append(try encryptAndHash(payload))
        finishStep()
        return out
    }
    func read(_ message: Data) throws -> Data {
        guard step < 3, (step % 2 == 0) != initiator else { throw PortholeError("handshake out of order") }
        var rest = Data(message)
        func take(_ n: Int) throws -> Data {
            if rest.count < n { throw PortholeError("handshake message too short") }
            let d = Data(rest.prefix(n))
            rest = Data(rest.dropFirst(n))
            return d
        }
        if step < 2 {
            re = try take(32)
            mixHash(re)
        }
        if step >= 1 {
            guard let mine = e else { throw PortholeError("handshake out of order") }
            if step == 1 { mixKey(try dh(mine, re)) }
            rs = try decryptAndHash(try take(48))
            mixKey(try dh(mine, rs))
        }
        let payload = try decryptAndHash(rest)
        finishStep()
        return payload
    }
}

func pairCommit(hostNonce: Data, hash: Data) -> Data { sha256(hostNonce + hash) }
func pairCode(hash: Data, hostNonce: Data, viewerNonce: Data) -> String {
    let m = hmac(hash, Data("porthole-sas".utf8) + hostNonce + viewerNonce)
    var v: UInt64 = 0
    for b in m.prefix(8) { v = v << 8 | UInt64(b) }
    return String(format: "%06d", Int(v % 1_000_000))
}
