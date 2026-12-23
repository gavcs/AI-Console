// aiconsole-vm: one program, in a lightweight Linux virtual machine of its own.
//
// The code runner's strongest sandbox (python/sandbox.py, "apple"). Each run
// boots its own small VM with Apple's Containerization (Virtualization.framework
// underneath): its own Linux kernel, nothing of this Mac's but the folders it is
// given. In it, the program runs as the given user id, with no capabilities, no
// new privileges, a read-only system, a /tmp in memory, a process limit, and
// the VM's memory and CPUs as its limits. No network unless --network.
//
//   aiconsole-vm check
//       Prints "ok" when this Mac can run it (macOS 26 or later, Apple silicon).
//   aiconsole-vm run --root DIR --kernel FILE --init IMAGE --image IMAGE --workdir DIR
//                    [--workspace DIR] [--share DIR]... [--layer FILE] [--env NAME=VALUE]... [--memory MB] [--cpus N]
//                    [--timeout SECONDS] [--network] [--uid N] [--gid N] [--cap NAME]...
//                    [--status FILE]
//                    -- PROGRAM [ARGS...]
//       --root      where images and their unpacked file systems are kept
//       --kernel    the Linux kernel (vmlinux) to boot
//       --init      the init image (vminitd), e.g. ghcr.io/apple/containerization/vminit:0.60.1
//       --image     the image to run in, e.g. docker.io/library/python:3.13-slim
//       --workdir   the program's working folder in the VM, e.g. /workspace
//       --workspace the folder of this Mac shared in at --workdir, read-write
//                   (without it, the folder --workdir names, at its own path)
//       --share     a folder of this Mac shared in at the same path, read-write
//       --layer     a chat's box: a disk that keeps what runs change in the system (what
//                   installs put there), over the image's own files. Made empty the first
//                   time; the image is unpacked once (under --root/bases) to be shared by
//                   every box. Without it, each run starts from the image, read-only.
//       --cap       a Linux capability the program gets, e.g. NET_RAW (none without it).
//                   For a user other than root they are ambient, so they survive exec.
//       --status    a JSON file written at the end: exit code, whether the time
//                   limit stopped it, an error
//   aiconsole-vm fetch-kernel --url URL --digest sha256:HEX [--member PATH] --out FILE
//       Downloads the kernel and checks its SHA-256. With --member, the download is
//       an archive (.tar.zst or other): only the kernel at PATH in it is kept
//       (following a symlink), the rest is deleted.
//       Progress lines on stderr: "aiconsole-vm: downloaded N of M MB".
//   The program's output is this process's output, its input this process's input.
//   Images are pulled the first time (progress lines on stderr start with "aiconsole-vm:").
//   Exit code: the program's; 125 when it could not be run.

import Containerization
import ContainerizationArchive
import ContainerizationExtras
import CryptoKit
import ContainerizationOCI
import ContainerizationOS
import ContainerizationEXT4
import SystemPackage
import Foundation

// MARK: - arguments

struct Options {
    var root = ""
    var kernel = ""
    var initImage = ""
    var image = ""
    var workdir = ""
    var workspace = ""
    var shares: [String] = []
    var env: [String] = []
    var memoryMB: UInt64 = 2048
    var cpus = 2
    var timeout: Double = 60
    var network = false
    var uid: UInt32 = 1000
    var gid: UInt32 = 1000
    var caps: [String] = []
    var layer = ""
    var status = ""
    var command: [String] = []
}

func fail(_ message: String) -> Never {
    FileHandle.standardError.write(Data("aiconsole-vm: \(message)\n".utf8))
    exit(125)
}

func parse(_ args: [String]) -> Options {
    var o = Options()
    var i = 0
    func value() -> String {
        i += 1
        guard i < args.count else { fail("\(args[i - 1]) needs a value") }
        return args[i]
    }
    while i < args.count {
        let a = args[i]
        switch a {
        case "--root": o.root = value()
        case "--kernel": o.kernel = value()
        case "--init": o.initImage = value()
        case "--image": o.image = value()
        case "--workdir": o.workdir = value()
        case "--workspace": o.workspace = value()
        case "--share": o.shares.append(value())
        case "--env": o.env.append(value())
        case "--memory": o.memoryMB = UInt64(value()) ?? o.memoryMB
        case "--cpus": o.cpus = Int(value()) ?? o.cpus
        case "--timeout": o.timeout = Double(value()) ?? o.timeout
        case "--network": o.network = true
        case "--uid": o.uid = UInt32(value()) ?? o.uid
        case "--gid": o.gid = UInt32(value()) ?? o.gid
        case "--cap": o.caps.append(value())
        case "--layer": o.layer = value()
        case "--status": o.status = value()
        case "--":
            o.command = Array(args[(i + 1)...])
            i = args.count
            continue
        default: fail("unknown option \(a)")
        }
        i += 1
    }
    for (name, v) in [("--root", o.root), ("--kernel", o.kernel), ("--init", o.initImage),
                      ("--image", o.image), ("--workdir", o.workdir)] where v.isEmpty {
        fail("\(name) is required")
    }
    if o.command.isEmpty { fail("no program to run (after --)") }
    for c in o.caps where (try? CapabilityName(rawValue: c)) == nil { fail("unknown capability \(c)") }
    return o
}

// MARK: - I/O

/// The program's output, onto this process's.
struct Out: Writer {
    let handle: FileHandle
    func write(_ data: Data) throws { try handle.write(contentsOf: data) }
    func close() throws {}
}

/// This process's input, for the program.
struct In: ReaderStream {
    func stream() -> AsyncStream<Data> {
        AsyncStream { continuation in
            Thread {
                while true {
                    let data = FileHandle.standardInput.availableData
                    if data.isEmpty {
                        continuation.finish()
                        return
                    }
                    continuation.yield(data)
                }
            }.start()
        }
    }
}

final class Flag: @unchecked Sendable {
    private let lock = NSLock()
    private var value = false
    func set() { lock.lock(); value = true; lock.unlock() }
    var isSet: Bool { lock.lock(); defer { lock.unlock() }; return value }
}

func writeStatus(_ path: String, _ fields: [String: Any]) {
    guard !path.isEmpty, let data = try? JSONSerialization.data(withJSONObject: fields) else { return }
    try? data.write(to: URL(fileURLWithPath: path), options: .atomic)
}

// MARK: - run

/// `reference` from the store, fetched (for this Mac's platform only) the first time.
func local(_ store: ImageStore, _ reference: String) async throws -> Containerization.Image {
    if let image = try? await store.get(reference: reference) {
        return image
    }
    FileHandle.standardError.write(Data("aiconsole-vm: fetching \(reference) (first run)\n".utf8))
    return try await store.pull(reference: reference, platform: Platform(arch: "arm64", os: "linux"))
}

/// A chat's box: the image unpacked once (shared by every box, read-only) and the chat's own
/// layer over it (made empty the first time), which keeps what its runs change.
func box(store root: String, image: Containerization.Image, reference: String,
         layer: String) async throws -> (Containerization.Mount, Containerization.Mount) {
    let fm = FileManager.default
    let bases = URL(fileURLWithPath: root).appendingPathComponent("bases")
    try fm.createDirectory(at: bases, withIntermediateDirectories: true)
    let name = image.digest.replacingOccurrences(of: ":", with: "-")
    let base = bases.appendingPathComponent("\(name).ext4")
    if !fm.fileExists(atPath: base.path) {
        FileHandle.standardError.write(Data("aiconsole-vm: preparing \(reference) for boxes (once)\n".utf8))
        let part = bases.appendingPathComponent("\(name).\(UUID().uuidString.prefix(8)).part")
        _ = try await EXT4Unpacker(capacityInBytes: 4.gib()).unpack(image, for: .current, at: part)
        if (try? fm.moveItem(at: part, to: base)) == nil {   // another run made it meanwhile
            try? fm.removeItem(at: part)
        }
    }
    if !fm.fileExists(atPath: layer) {
        try fm.createDirectory(at: URL(fileURLWithPath: layer).deletingLastPathComponent(),
                               withIntermediateDirectories: true)
        let formatter = try EXT4.Formatter(FilePath(layer), minDiskSize: 8.gib())   // sparse: grows as used
        try formatter.close()
    }
    return (Containerization.Mount.block(format: "ext4", source: base.path, destination: "/", options: ["ro"]),
            // discard: what a run deletes (a package manager's downloads) is given back to the Mac's
            // disk at once, so the box's sparse file holds only what is kept.
            Containerization.Mount.block(format: "ext4", source: layer, destination: "/", options: ["discard"]))
}

func run(_ o: Options) async -> Int32 {
    let started = Date()
    let timedOut = Flag()
    var status: [String: Any] = [:]
    do {
        let kernel = Kernel(path: URL(fileURLWithPath: o.kernel), platform: .linuxArm)
        FileHandle.standardError.write(Data("aiconsole-vm: starting\n".utf8))
        // Only the images' Linux-on-Apple-silicon variants (a plain pull takes every platform's).
        let store = try ImageStore(path: URL(fileURLWithPath: o.root))
        _ = try await local(store, o.initImage)
        let image = try await local(store, o.image)
        var manager = try await ContainerManager(
            kernel: kernel, initfsReference: o.initImage, imageStore: store, network: nil)
        let id = "aiconsole-" + UUID().uuidString.prefix(8).lowercased()
        let memory = o.memoryMB.mib()
        let resources = VMResources(cpus: o.cpus, memoryInBytes: memory + VMResources.guestMemoryOverhead)
        let configure: (inout LinuxContainer.Configuration) throws -> Void = { config in
            config.cpus = o.cpus
            config.memoryInBytes = memory
            config.hostname = "sandbox"
            config.process.arguments = o.command
            config.process.workingDirectory = o.workdir
            config.process.environmentVariables =
                ["PATH=/usr/local/bin:/usr/local/sbin:/usr/bin:/usr/sbin:/bin:/sbin"] + o.env
            config.process.user = ContainerizationOCI.User(uid: o.uid, gid: o.gid)
            // None at all, unless the run was allowed some: then only those.
            let caps = o.caps.compactMap { try? CapabilityName(rawValue: $0) }
            config.process.capabilities = caps.isEmpty ? LinuxCapabilities()
                : o.uid == 0 ? LinuxCapabilities(bounding: caps, effective: caps, permitted: caps)
                : LinuxCapabilities(bounding: caps, effective: caps, inheritable: caps, permitted: caps, ambient: caps)
            config.process.noNewPrivileges = true
            config.process.rlimits = [
                LinuxRLimit(kind: .numberOfProcesses, hard: 64, soft: 64),
                LinuxRLimit(kind: .fileSize, hard: 200 << 20, soft: 200 << 20),
                LinuxRLimit(kind: .coreFileSize, hard: 0, soft: 0),
            ]
            config.process.stdin = In()
            config.process.stdout = Out(handle: FileHandle.standardOutput)
            config.process.stderr = Out(handle: FileHandle.standardError)
            config.mounts.append(.any(type: "tmpfs", source: "tmpfs", destination: "/tmp",
                                      options: ["nosuid", "nodev", "mode=1777", "size=262144k"]))
            // The workspace at the working folder (a path of its own, such as /workspace, so
            // nothing in the VM names this Mac's folders), or the working folder at its own path.
            config.mounts.append(.share(source: o.workspace.isEmpty ? o.workdir : o.workspace,
                                        destination: o.workdir))
            for dir in Set(o.shares) where dir != o.workdir {
                config.mounts.append(.share(source: dir, destination: dir))
            }
            if o.network {
                // Virtualization's own NAT (no entitlement beyond virtualization, unlike vmnet):
                // macOS serves 192.168.64.0/24 to its VMs, with this Mac at .1 (and its DNS).
                let host = UInt8.random(in: 100...250)
                config.interfaces = [try NATInterface(ipv4Address: CIDRv4("192.168.64.\(host)/24"),
                                                      ipv4Gateway: IPv4Address("192.168.64.1"))]
                config.dns = DNS(nameservers: ["192.168.64.1"])
            }
        }
        let container: LinuxContainer
        if o.layer.isEmpty {
            container = try await manager.create(id, image: image, rootfsSizeInBytes: 4.gib(), readOnly: true,
                                                 networking: false, vm: resources, configuration: configure)
        } else {
            let (base, layer) = try await box(store: o.root, image: image, reference: o.image, layer: o.layer)
            container = try await manager.create(id, image: image, rootfs: base, writableLayer: layer,
                                                 networking: false, vm: resources, configuration: configure)
        }
        defer { try? manager.delete(id) }
        try await container.create()
        try await container.start()
        status["boot_seconds"] = Date().timeIntervalSince(started)
        // The time limit: the whole VM goes.
        let limit = Task {
            try await Task.sleep(nanoseconds: UInt64(o.timeout * 1_000_000_000))
            timedOut.set()
            try? await container.kill(.kill)
        }
        let exit = try await container.wait()
        limit.cancel()
        try? await container.stop()
        status["exit_code"] = exit.exitCode
        status["timed_out"] = timedOut.isSet
        status["seconds"] = Date().timeIntervalSince(started)
        writeStatus(o.status, status)
        return exit.exitCode
    } catch {
        status["error"] = "\(error)"
        status["timed_out"] = timedOut.isSet
        writeStatus(o.status, status)
        FileHandle.standardError.write(Data("aiconsole-vm: \(error)\n".utf8))
        return 125
    }
}

// MARK: - the kernel

final class Download: NSObject, URLSessionDownloadDelegate, @unchecked Sendable {
    private var continuation: CheckedContinuation<URL, Error>?
    private var lastReport = Date.distantPast
    private let keepAt: URL

    init(keepAt: URL) { self.keepAt = keepAt }

    func fetch(_ url: URL) async throws -> URL {
        try await withCheckedThrowingContinuation { c in
            continuation = c
            let session = URLSession(configuration: .ephemeral, delegate: self, delegateQueue: nil)
            session.downloadTask(with: url).resume()
        }
    }

    func urlSession(_ session: URLSession, downloadTask: URLSessionDownloadTask, didWriteData _: Int64,
                    totalBytesWritten done: Int64, totalBytesExpectedToWrite total: Int64) {
        guard Date().timeIntervalSince(lastReport) > 0.5 else { return }
        lastReport = Date()
        let mb = { (n: Int64) in String(n / 1_048_576) }
        FileHandle.standardError.write(Data("aiconsole-vm: downloaded \(mb(done)) of \(total > 0 ? mb(total) : "?") MB\n".utf8))
    }

    func urlSession(_ session: URLSession, downloadTask: URLSessionDownloadTask, didFinishDownloadingTo location: URL) {
        // (the file is gone once this returns: move it first)
        try? FileManager.default.removeItem(at: keepAt)
        do {
            if let http = downloadTask.response as? HTTPURLResponse, http.statusCode != 200 {
                throw URLError(.badServerResponse, userInfo: [NSLocalizedDescriptionKey: "the server answered \(http.statusCode)"])
            }
            try FileManager.default.moveItem(at: location, to: keepAt)
            continuation?.resume(returning: keepAt)
        } catch {
            continuation?.resume(throwing: error)
        }
        continuation = nil
        session.finishTasksAndInvalidate()
    }

    func urlSession(_ session: URLSession, task: URLSessionTask, didCompleteWithError error: Error?) {
        if let error, let c = continuation {
            continuation = nil
            c.resume(throwing: error)
        }
        session.finishTasksAndInvalidate()
    }
}

func sha256(of file: URL) throws -> String {
    let handle = try FileHandle(forReadingFrom: file)
    defer { try? handle.close() }
    var hash = SHA256()
    while let chunk = try handle.read(upToCount: 4 << 20), !chunk.isEmpty {
        hash.update(data: chunk)
    }
    return hash.finalize().map { String(format: "%02x", $0) }.joined()
}

func fetchKernel(_ args: [String]) async -> Int32 {
    var url = "", digest = "", member = "", out = ""
    var i = 0
    while i + 1 < args.count {
        switch args[i] {
        case "--url": url = args[i + 1]
        case "--digest": digest = args[i + 1]
        case "--member": member = args[i + 1]
        case "--out": out = args[i + 1]
        default: fail("unknown option \(args[i])")
        }
        i += 2
    }
    guard let source = URL(string: url), !digest.isEmpty, !out.isEmpty else {
        fail("fetch-kernel needs --url, --digest and --out")
    }
    let target = URL(fileURLWithPath: out)
    let archive = target.deletingLastPathComponent().appendingPathComponent(".kernel-download")
    defer { try? FileManager.default.removeItem(at: archive) }
    do {
        try FileManager.default.createDirectory(at: target.deletingLastPathComponent(), withIntermediateDirectories: true)
        _ = try await Download(keepAt: archive).fetch(source)
        let got = try sha256(of: archive)
        let want = digest.hasPrefix("sha256:") ? String(digest.dropFirst(7)) : digest
        guard got == want.lowercased() else {
            fail("the download's checksum is sha256:\(got), not \(digest): not used")
        }
        if member.isEmpty {                     // the kernel itself
            try? FileManager.default.removeItem(at: target)
            try FileManager.default.moveItem(at: archive, to: target)
            print("ok \((try? FileManager.default.attributesOfItem(atPath: out)[.size] as? Int) ?? 0)")
            return 0
        }
        FileHandle.standardError.write(Data("aiconsole-vm: checksum matches; taking out the kernel\n".utf8))
        var path = member
        var reader = try ArchiveReader(file: archive)
        var (entry, data) = try reader.extractFile(path: path)
        if entry.fileType == .symbolicLink, let link = entry.symlinkTarget {
            reader = try ArchiveReader(file: archive)       // (the first read moved past it)
            path = URL(filePath: path).deletingLastPathComponent().appending(path: link).standardized.relativePath
            data = try reader.extractFile(path: path).1
        }
        guard data.count > 1_000_000 else { fail("\(path) in the archive is not a kernel (\(data.count) bytes)") }
        try data.write(to: target, options: .atomic)
        print("ok \(data.count)")
        return 0
    } catch {
        fail("could not get the kernel: \(error)")
    }
}

// MARK: - main

let args = Array(CommandLine.arguments.dropFirst())
switch args.first {
case "check":
    #if arch(arm64)
    if #available(macOS 26, *) {
        print("ok")
        exit(0)
    }
    print("needs macOS 26 or later")
    exit(1)
    #else
    print("needs a Mac with Apple silicon")
    exit(1)
    #endif
case "fetch-kernel":
    exit(await fetchKernel(Array(args.dropFirst())))
case "run":
    let options = parse(Array(args.dropFirst()))
    let code = await run(options)
    exit(code)
default:
    fail("usage: aiconsole-vm check | run [options] -- program [args...]")
}
