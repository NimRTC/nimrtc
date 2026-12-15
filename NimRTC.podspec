# NimRTC.podspec
#
# ==============
# CocoaPods spec for the NimRTC iOS XCFramework.
#
# ## What this ships
#
# `NimRTC.xcframework` (device + simulator slices), produced by
# `scripts/package_ios_xcframework.sh`.  Each slice is one merged
# `libnimrtc.a` plus a `Headers/` tree, so a consumer gets the whole
# closure (engine, its ~55 private modules, and the vendored archives)
# from a single `pod` line.
#
# ## Usage
#
#   scripts/package_ios_xcframework.sh            # writes ./NimRTC.xcframework
#   pod lib lint NimRTC.podspec                  # verify the spec
#   pod spec lint NimRTC.podspec                 # verify against the artefact
#
# A released spec would point `source` at the git tag and drop the local
# `vendored_frameworks` path in favour of `prepare_command` unpacking the
# published archive; the local form is what a consumer of this tree uses.
#
# ## Frameworks
#
# The same platform frameworks `scripts/package_ios_xcframework.sh` links
# its probe against: the Apple media paths (AVFoundation, CoreMedia,
# CoreVideo, VideoToolbox, Metal, QuartzCore), Core* basics, Security, and
# UIKit.  AVFAudio / AudioToolbox / CoreAudio come from the audio_device
# module's AVAudioSession backend.

Pod::Spec.new do |s|
  s.name             = 'NimRTC'
  s.version          = '1.4.0'
  s.summary          = 'Native C++20 WebRTC alternative for AI agents and embedded devices.'
  s.description      = <<-DESC
    NimRTC is a native C++20 WebRTC alternative, built from scratch as a
    modular engine with pluggable backends (DTLS, RTP, 3A codecs). It is
    not a fork of libwebrtc.

    This pod ships the iOS XCFramework: one merged static library per
    slice plus the public headers, so the whole engine closure links from
    a single dependency.
  DESC
  s.homepage         = 'https://github.com/NimRTC/nimrtc'
  s.license          = { :type => 'Apache-2.0', :file => 'LICENSE' }
  s.author           = { 'NimRTC' => 'dev@nimrtc.example' }
  s.source           = { :git => 'https://github.com/NimRTC/nimrtc.git', :tag => s.version.to_s }

  s.ios.deployment_target = '16.0'

  # The artefact is produced by scripts/package_ios_xcframework.sh and is
  # not checked in, so the spec consumes the local build output.
  s.vendored_frameworks = 'NimRTC.xcframework'

  s.frameworks = 'AVFAudio', 'AVFoundation', 'AudioToolbox', 'CoreAudio',
                 'CoreFoundation', 'CoreGraphics', 'CoreMedia', 'CoreVideo',
                 'Foundation', 'Metal', 'QuartzCore', 'Security', 'UIKit',
                 'VideoToolbox'

  s.libraries = 'c++'
  s.requires_arc = true
  s.static_framework = true
end
