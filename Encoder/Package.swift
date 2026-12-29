// swift-tools-version: 6.0
import PackageDescription
let package = Package(
    name: "BloodEncoder",
    platforms: [.macOS(.v15)],
    targets: [.executableTarget(name: "BloodDesk", swiftSettings: [.swiftLanguageMode(.v5)])]
)
