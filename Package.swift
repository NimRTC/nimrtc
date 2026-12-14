// swift-tools-version:5.7
//
// Package.swift
// =============
// Swift Package Manager manifest for the NimRTC iOS XCFramework.
//
// ## What this ships
//
// `NimRTC.xcframework` (device + simulator slices), produced by
// `scripts/package_ios_xcframework.sh`.  Each slice is one merged
// `libnimrtc.a` plus a `Headers/` tree, so a consumer gets the whole
// closure (engine, its ~55 private modules, and the vendored archives)
// from a single `import`-able binary target.
//
// ## Why a local path
//
// The XCFramework is a build artefact, not something checked in.  Run the
// packaging script first, then point the binary target at the result:
//
//   scripts/package_ios_xcframework.sh            # writes ./NimRTC.xcframework
//   swift build
//
// A released package would swap `path:` for a `url:` + `checksum:` pair
// (or a zip artifact bundle) once the artefact is published.
//
// ## Platforms
//
// The archive is built for iOS 16.0 (the deployment target
// `scripts/package_ios_xcframework.sh` uses by default).

import PackageDescription

let package = Package(
    name: "NimRTC",
    platforms: [
        .iOS(.v16)
    ],
    products: [
        .library(name: "NimRTC", targets: ["NimRTC"])
    ],
    targets: [
        .binaryTarget(
            name: "NimRTC",
            path: "NimRTC.xcframework"
        )
    ]
)
