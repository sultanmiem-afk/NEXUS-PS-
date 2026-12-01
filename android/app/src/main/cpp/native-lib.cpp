#include <jni.h>

#include "Ps1System.hpp"

#include <cstdint>
#include <algorithm>
#include <memory>
#include <mutex>
#include <vector>

#include <utility>

namespace {
std::unique_ptr<nexus::ps1::Ps1System> gSystem;
std::mutex gSystemMutex;
std::uint16_t gControllerButtons = 0;
std::uint8_t gAnalogX = 128;
std::uint8_t gAnalogY = 128;
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_sultanmiem_nexusps_MainActivity_nativeCoreVersion(JNIEnv* env, jobject) {
    return env->NewStringUTF("NEXUS-PS native PS1 core");
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_sultanmiem_nexusps_MainActivity_nativeLoadBios(
    JNIEnv* env, jobject, jbyteArray image) {
    std::lock_guard<std::mutex> lock(gSystemMutex);
    if (image == nullptr) return JNI_FALSE;

    const jsize length = env->GetArrayLength(image);
    if (length != static_cast<jsize>(nexus::ps1::BiosRom::kSize)) {
        return JNI_FALSE;
    }

    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(length));
    env->GetByteArrayRegion(image, 0, length,
        reinterpret_cast<jbyte*>(bytes.data()));
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return JNI_FALSE;
    }

    auto candidate = std::make_unique<nexus::ps1::Ps1System>();
    if (!candidate->loadBios(bytes) || !candidate->memory().bios().loaded()) {
        return JNI_FALSE;
    }

    // Keep the BIOS mapped in the native machine. Do not step the CPU here:
    // the Android app UI opens directly and the PS1 BIOS boot animation is not run.
    candidate->memory().controller().setButtons(gControllerButtons);
    candidate->memory().controller().setAnalogMode(true);
    candidate->memory().controller().setAnalogAxes(gAnalogX, gAnalogY);
    gSystem = std::move(candidate);
    return JNI_TRUE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_sultanmiem_nexusps_MainActivity_nativeBiosLoaded(JNIEnv*, jobject) {
    std::lock_guard<std::mutex> lock(gSystemMutex);
    return (gSystem != nullptr && gSystem->memory().bios().loaded())
        ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jlong JNICALL
Java_com_sultanmiem_nexusps_MainActivity_nativeRunForCycles(
    JNIEnv*, jobject, jlong cycleBudget) {
    std::lock_guard<std::mutex> lock(gSystemMutex);
    if (gSystem == nullptr || cycleBudget <= 0) return 0;
    const auto result = gSystem->runForCycles(static_cast<std::uint64_t>(cycleBudget));
    return static_cast<jlong>(result.cyclesExecuted);
}

extern "C" JNIEXPORT void JNICALL
Java_com_sultanmiem_nexusps_MainActivity_nativeSetControllerButtons(
    JNIEnv*, jobject, jint pressedMask) {
    std::lock_guard<std::mutex> lock(gSystemMutex);
    gControllerButtons = static_cast<std::uint16_t>(pressedMask & 0xFFFF);
    if (gSystem != nullptr) {
        gSystem->memory().controller().setButtons(gControllerButtons);
    }
}

extern "C" JNIEXPORT void JNICALL
Java_com_sultanmiem_nexusps_MainActivity_nativeSetControllerAnalogAxes(
    JNIEnv*, jobject, jint x, jint y) {
    std::lock_guard<std::mutex> lock(gSystemMutex);
    const auto clampAxis = [](jint value) -> std::uint8_t {
        return static_cast<std::uint8_t>(value < 0 ? 0 : (value > 255 ? 255 : value));
    };
    gAnalogX = clampAxis(x);
    gAnalogY = clampAxis(y);
    if (gSystem != nullptr) {
        gSystem->memory().controller().setAnalogAxes(gAnalogX, gAnalogY);
    }
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_sultanmiem_nexusps_MainActivity_nativeLoadDiscImage(
    JNIEnv* env, jobject, jbyteArray image) {
    std::lock_guard<std::mutex> lock(gSystemMutex);
    if (image == nullptr || gSystem == nullptr ||
        !gSystem->memory().bios().loaded()) return JNI_FALSE;

    const jsize length = env->GetArrayLength(image);
    if (length < 2048) return JNI_FALSE;

    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(length));
    env->GetByteArrayRegion(image, 0, length,
        reinterpret_cast<jbyte*>(bytes.data()));
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return JNI_FALSE;
    }
    return gSystem->loadDiscImage(bytes) ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_sultanmiem_nexusps_MainActivity_nativeLoadDiscCue(
    JNIEnv* env, jobject, jstring cueText, jstring binFilename, jbyteArray image) {
    std::lock_guard<std::mutex> lock(gSystemMutex);
    if (cueText == nullptr || binFilename == nullptr || image == nullptr ||
        gSystem == nullptr || !gSystem->memory().bios().loaded()) return JNI_FALSE;
    const char* cueChars = env->GetStringUTFChars(cueText, nullptr);
    if (cueChars == nullptr) return JNI_FALSE;
    const char* filenameChars = env->GetStringUTFChars(binFilename, nullptr);
    if (filenameChars == nullptr) {
        env->ReleaseStringUTFChars(cueText, cueChars);
        return JNI_FALSE;
    }
    const jsize length = env->GetArrayLength(image);
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(length));
    env->GetByteArrayRegion(image, 0, length, reinterpret_cast<jbyte*>(bytes.data()));
    const bool exception = env->ExceptionCheck();
    if (exception) env->ExceptionClear();
    const bool loaded = !exception && length >= 2048 &&
        gSystem->loadDiscCue(cueChars, filenameChars, std::move(bytes));
    env->ReleaseStringUTFChars(cueText, cueChars);
    env->ReleaseStringUTFChars(binFilename, filenameChars);
    return loaded ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jintArray JNICALL
Java_com_sultanmiem_nexusps_MainActivity_nativeCopyDisplayFrame(
    JNIEnv* env, jobject) {
    // Display refresh runs on Android's UI thread. Never block that thread
    // behind a long CPU execution batch; skip this refresh and try next frame.
    std::unique_lock<std::mutex> lock(gSystemMutex, std::try_to_lock);
    constexpr jint kMaxWidth = 640;
    constexpr jint kMaxHeight = 512;
    if (!lock.owns_lock() || gSystem == nullptr) return env->NewIntArray(0);

    std::vector<std::uint32_t> pixels(static_cast<std::size_t>(kMaxWidth) * kMaxHeight);
    std::uint32_t width = 0, height = 0;
    if (!gSystem->gpu().copyDisplayToRgba8888(
            pixels.data(), pixels.size(), width, height)) return env->NewIntArray(0);

    const jsize pixelCount = static_cast<jsize>(width * height);
    jintArray result = env->NewIntArray(2 + pixelCount);
    if (result == nullptr) return nullptr;
    const jint header[2] = {static_cast<jint>(width), static_cast<jint>(height)};
    env->SetIntArrayRegion(result, 0, 2, header);
    std::vector<jint> packed(static_cast<std::size_t>(pixelCount));
    for (std::uint32_t y = 0; y < height; ++y) {
        const auto* row = pixels.data() + static_cast<std::size_t>(y) * kMaxWidth;
        std::copy(row, row + width, packed.data() + static_cast<std::size_t>(y) * width);
    }
    env->SetIntArrayRegion(result, 2, pixelCount, packed.data());
    return result;
}


extern "C" JNIEXPORT jshortArray JNICALL
Java_com_sultanmiem_nexusps_MainActivity_nativeReadAudioSamples(
    JNIEnv* env, jobject, jint maxFrames) {
    // Audio is best-effort; do not stall its worker waiting for a CPU batch.
    std::unique_lock<std::mutex> lock(gSystemMutex, std::try_to_lock);
    if (!lock.owns_lock() || gSystem == nullptr || maxFrames <= 0)
        return env->NewShortArray(0);

    const jint frames = std::min(maxFrames, 2048);
    std::vector<jshort> interleaved;
    interleaved.reserve(static_cast<std::size_t>(frames) * 2u);
    nexus::ps1::Spu::StereoSample sample{};
    for (jint i = 0; i < frames && gSystem->popAudioSample(sample); ++i) {
        interleaved.push_back(static_cast<jshort>(sample.left));
        interleaved.push_back(static_cast<jshort>(sample.right));
    }

    jshortArray result = env->NewShortArray(static_cast<jsize>(interleaved.size()));
    if (result == nullptr) return nullptr;
    if (!interleaved.empty()) {
        env->SetShortArrayRegion(result, 0, static_cast<jsize>(interleaved.size()),
                                 interleaved.data());
    }
    return result;
}
