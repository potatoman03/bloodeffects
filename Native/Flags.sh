# Shared build settings. Source from the Native directory using bash.
CXX=(xcrun clang++ -arch arm64 -std=c++17 -O3 -fobjc-arc -fvisibility=hidden -mmacosx-version-min=26.0 -IStream/build -IMac -Wall -Wextra)
MEDIA=(build/Movie.o Stream/build/libBloodStream.a -framework Foundation -framework AVFoundation -framework CoreVideo -framework CoreMedia -framework VideoToolbox -framework AudioToolbox -framework Accelerate)
