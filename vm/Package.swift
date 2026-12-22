// swift-tools-version: 6.2
// aiconsole-vm: runs one program in a lightweight Linux virtual machine of its
// own, with Apple's Containerization (macOS 26 or later, Apple silicon). The code
// runner (python/sandbox.py) uses it as its strongest sandbox. See main.swift.
import PackageDescription

let package = Package(
    name: "aiconsole-vm",
    platforms: [.macOS("26.0")],
    dependencies: [
        // The version whose init image (ghcr.io/apple/containerization/vminit:<version>) it uses.
        .package(url: "https://github.com/apple/containerization.git", exact: "0.60.1"),
        // (already one of Containerization's own: FilePath, for formatting a chat's box)
        .package(url: "https://github.com/apple/swift-system.git", from: "1.6.4"),
    ],
    targets: [
        .executableTarget(
            name: "aiconsole-vm",
            dependencies: [
                .product(name: "Containerization", package: "containerization"),
                .product(name: "ContainerizationOCI", package: "containerization"),
                .product(name: "ContainerizationExtras", package: "containerization"),
                .product(name: "ContainerizationArchive", package: "containerization"),
                .product(name: "ContainerizationOS", package: "containerization"),
                .product(name: "ContainerizationEXT4", package: "containerization"),
                .product(name: "SystemPackage", package: "swift-system"),
            ]
        ),
    ]
)
