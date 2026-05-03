#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <numeric>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#define popen _wpopen
#define pclose _pclose
#endif

extern "C" {
#include "aubio.h"
}

namespace fs = std::filesystem;

constexpr double pi = 3.14159265358979323846;

enum class BackendMode {
    Builtin,
    Aubio,
    Both,
};

struct Options {
    std::wstring inputPath;
    std::wstring outputPath;
    std::wstring ffmpegPath = L"ffmpeg";
    int sampleRate = 44100;
    int fftSize = 2048;
    int hopSize = 512;
    double threshold = 1.35;
    double minInterval = 0.075;
    double minTempo = 60.0;
    double maxTempo = 240.0;
    double hintBpm = 0.0;
    double aubioThreshold = 0.18;
    BackendMode backend = BackendMode::Aubio;
    bool pretty = false;
};

struct Onset {
    double time = 0.0;
    double strength = 0.0;
    double confidence = 0.0;
    std::string band = "all";
};

struct AnalysisResult {
    std::string backend = "builtin";
    double duration = 0.0;
    double bpm = 0.0;
    double confidence = 0.0;
    std::vector<double> beats;
    std::vector<Onset> onsets;
};

struct RunResult {
    bool hasBuiltin = false;
    bool hasAubio = false;
    AnalysisResult builtin;
    AnalysisResult aubio;
};

static std::wstring toWide(const std::string& text) {
    if (text.empty()) {
        return {};
    }

    int size = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
    if (size <= 0) {
        return {};
    }

    std::wstring result(size - 1, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, result.data(), size);
    return result;
}

static std::string toUtf8(const std::wstring& text) {
    if (text.empty()) {
        return {};
    }

    int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (size <= 0) {
        return {};
    }

    std::string result(size - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, result.data(), size, nullptr, nullptr);
    return result;
}

static std::wstring quoteArg(const std::wstring& arg) {
    std::wstring result = L"\"";
    for (wchar_t ch : arg) {
        if (ch == L'"') {
            result += L"\\\"";
        } else {
            result += ch;
        }
    }
    result += L"\"";
    return result;
}

static std::wstring quoteExecutable(const std::wstring& arg) {
    if (arg.find_first_of(L" \t\"") == std::wstring::npos) {
        return arg;
    }
    return quoteArg(arg);
}

static void printUsage() {
    std::cerr
        << "AudioAnalyzer demo\n"
        << "Usage:\n"
        << "  AudioAnalyzer.exe --input <audio> [--output result.json]\n"
        << "                    [--backend aubio|builtin|both]\n"
        << "                    [--ffmpeg ffmpeg.exe] [--threshold 1.35]\n"
        << "                    [--aubio-threshold 0.18]\n"
        << "                    [--min-interval 0.075] [--hint-bpm 192]\n"
        << "                    [--pretty]\n";
}

static std::optional<double> parseDouble(const std::wstring& text) {
    try {
        size_t consumed = 0;
        double value = std::stod(text, &consumed);
        if (consumed != text.size()) {
            return std::nullopt;
        }
        return value;
    } catch (...) {
        return std::nullopt;
    }
}

static std::optional<int> parseInt(const std::wstring& text) {
    try {
        size_t consumed = 0;
        int value = std::stoi(text, &consumed);
        if (consumed != text.size()) {
            return std::nullopt;
        }
        return value;
    } catch (...) {
        return std::nullopt;
    }
}

static std::optional<BackendMode> parseBackendMode(const std::wstring& text) {
    if (text == L"builtin") {
        return BackendMode::Builtin;
    }
    if (text == L"aubio") {
        return BackendMode::Aubio;
    }
    if (text == L"both") {
        return BackendMode::Both;
    }
    return std::nullopt;
}

static std::optional<Options> parseOptions(int argc, wchar_t* argv[]) {
    Options options;

    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        auto requireValue = [&](const wchar_t* name) -> std::optional<std::wstring> {
            if (i + 1 >= argc) {
                std::wcerr << L"Missing value for " << name << L"\n";
                return std::nullopt;
            }
            return std::wstring(argv[++i]);
        };

        if (arg == L"--input" || arg == L"-i") {
            auto value = requireValue(L"--input");
            if (!value) {
                return std::nullopt;
            }
            options.inputPath = *value;
        } else if (arg == L"--output" || arg == L"-o") {
            auto value = requireValue(L"--output");
            if (!value) {
                return std::nullopt;
            }
            options.outputPath = *value;
        } else if (arg == L"--ffmpeg") {
            auto value = requireValue(L"--ffmpeg");
            if (!value) {
                return std::nullopt;
            }
            options.ffmpegPath = *value;
        } else if (arg == L"--backend") {
            auto value = requireValue(L"--backend");
            if (!value) {
                return std::nullopt;
            }
            auto backend = parseBackendMode(*value);
            if (!backend) {
                std::wcerr << L"Invalid backend: " << *value << L"\n";
                return std::nullopt;
            }
            options.backend = *backend;
        } else if (arg == L"--threshold") {
            auto value = requireValue(L"--threshold");
            if (!value) {
                return std::nullopt;
            }
            auto parsed = parseDouble(*value);
            if (!parsed) {
                std::wcerr << L"Invalid threshold: " << *value << L"\n";
                return std::nullopt;
            }
            options.threshold = *parsed;
        } else if (arg == L"--aubio-threshold") {
            auto value = requireValue(L"--aubio-threshold");
            if (!value) {
                return std::nullopt;
            }
            auto parsed = parseDouble(*value);
            if (!parsed || *parsed < 0.0) {
                std::wcerr << L"Invalid aubio threshold: " << *value << L"\n";
                return std::nullopt;
            }
            options.aubioThreshold = *parsed;
        } else if (arg == L"--min-interval") {
            auto value = requireValue(L"--min-interval");
            if (!value) {
                return std::nullopt;
            }
            auto parsed = parseDouble(*value);
            if (!parsed) {
                std::wcerr << L"Invalid min interval: " << *value << L"\n";
                return std::nullopt;
            }
            options.minInterval = *parsed;
        } else if (arg == L"--sample-rate") {
            auto value = requireValue(L"--sample-rate");
            if (!value) {
                return std::nullopt;
            }
            auto parsed = parseInt(*value);
            if (!parsed || *parsed <= 0) {
                std::wcerr << L"Invalid sample rate: " << *value << L"\n";
                return std::nullopt;
            }
            options.sampleRate = *parsed;
        } else if (arg == L"--hint-bpm") {
            auto value = requireValue(L"--hint-bpm");
            if (!value) {
                return std::nullopt;
            }
            auto parsed = parseDouble(*value);
            if (!parsed || *parsed <= 0.0) {
                std::wcerr << L"Invalid hint BPM: " << *value << L"\n";
                return std::nullopt;
            }
            options.hintBpm = *parsed;
        } else if (arg == L"--pretty") {
            options.pretty = true;
        } else if (arg == L"--help" || arg == L"-h") {
            printUsage();
            std::exit(0);
        } else {
            std::wcerr << L"Unknown argument: " << arg << L"\n";
            return std::nullopt;
        }
    }

    if (options.inputPath.empty()) {
        std::cerr << "Missing --input\n";
        return std::nullopt;
    }

    if (options.fftSize <= 0 || (options.fftSize & (options.fftSize - 1)) != 0) {
        std::cerr << "fftSize must be a power of two\n";
        return std::nullopt;
    }

    return options;
}

static std::wstring buildFfmpegCommand(const Options& options) {
    std::wstringstream command;
    command << quoteExecutable(options.ffmpegPath)
            << L" -hide_banner -loglevel error -nostdin -i "
            << quoteArg(options.inputPath)
            << L" -vn -ac 1 -ar " << options.sampleRate
            << L" -f f32le pipe:1";
    return command.str();
}

static std::optional<std::vector<float>> decodeAudioWithFfmpeg(const Options& options) {
    std::wstring command = buildFfmpegCommand(options);
    FILE* pipe = popen(command.c_str(), L"rb");
    if (!pipe) {
        std::wcerr << L"Failed to start ffmpeg. Command: " << command << L"\n";
        return std::nullopt;
    }

#ifdef _WIN32
    _setmode(_fileno(pipe), _O_BINARY);
#endif

    std::vector<float> samples;
    std::vector<float> buffer(16384);

    while (true) {
        size_t readCount = std::fread(buffer.data(), sizeof(float), buffer.size(), pipe);
        if (readCount > 0) {
            samples.insert(samples.end(), buffer.begin(), buffer.begin() + readCount);
        }
        if (readCount < buffer.size()) {
            if (std::feof(pipe)) {
                break;
            }
            if (std::ferror(pipe)) {
                std::cerr << "Error while reading ffmpeg output\n";
                pclose(pipe);
                return std::nullopt;
            }
        }
    }

    int exitCode = pclose(pipe);
    if (exitCode != 0 || samples.empty()) {
        std::wcerr << L"ffmpeg failed or decoded no samples. Exit code: " << exitCode << L"\n";
        return std::nullopt;
    }

    return samples;
}

static std::vector<double> makeHannWindow(int size) {
    std::vector<double> window(size);
    for (int i = 0; i < size; ++i) {
        window[i] = 0.5 - 0.5 * std::cos(2.0 * pi * i / (size - 1));
    }
    return window;
}

static void fft(std::vector<std::complex<double>>& data) {
    int n = static_cast<int>(data.size());

    for (int i = 1, j = 0; i < n; ++i) {
        int bit = n >> 1;
        for (; (j & bit) != 0; bit >>= 1) {
            j ^= bit;
        }
        j ^= bit;

        if (i < j) {
            std::swap(data[i], data[j]);
        }
    }

    for (int len = 2; len <= n; len <<= 1) {
        double angle = -2.0 * pi / len;
        std::complex<double> wlen(std::cos(angle), std::sin(angle));

        for (int i = 0; i < n; i += len) {
            std::complex<double> w(1.0, 0.0);
            for (int j = 0; j < len / 2; ++j) {
                std::complex<double> u = data[i + j];
                std::complex<double> v = data[i + j + len / 2] * w;
                data[i + j] = u + v;
                data[i + j + len / 2] = u - v;
                w *= wlen;
            }
        }
    }
}

static int frequencyToBin(double frequency, int fftSize, int sampleRate) {
    double bin = frequency * fftSize / sampleRate;
    return std::clamp(static_cast<int>(std::round(bin)), 0, fftSize / 2 - 1);
}

static double localMean(const std::vector<double>& values, int center, int radius) {
    int begin = std::max(0, center - radius);
    int end = std::min(static_cast<int>(values.size()), center + radius + 1);
    if (begin >= end) {
        return 0.0;
    }

    double sum = std::accumulate(values.begin() + begin, values.begin() + end, 0.0);
    return sum / (end - begin);
}

static double localStdDev(const std::vector<double>& values, int center, int radius, double mean) {
    int begin = std::max(0, center - radius);
    int end = std::min(static_cast<int>(values.size()), center + radius + 1);
    if (begin >= end) {
        return 0.0;
    }

    double sum = 0.0;
    for (int i = begin; i < end; ++i) {
        double diff = values[i] - mean;
        sum += diff * diff;
    }

    return std::sqrt(sum / (end - begin));
}

static std::string classifyBand(double kick, double snare, double hat) {
    if (kick >= snare && kick >= hat) {
        return "kick";
    }
    if (snare >= kick && snare >= hat) {
        return "snare";
    }
    return "hat";
}

static double estimateTempo(const std::vector<double>& onsetEnvelope, const Options& options, double& confidence) {
    if (options.hintBpm > 0.0) {
        confidence = 1.0;
        return options.hintBpm;
    }

    if (onsetEnvelope.size() < 8) {
        confidence = 0.0;
        return 0.0;
    }

    double framesPerSecond = static_cast<double>(options.sampleRate) / options.hopSize;
    int minLag = std::max(1, static_cast<int>(std::floor(60.0 * framesPerSecond / options.maxTempo)));
    int maxLag = std::min(static_cast<int>(onsetEnvelope.size()) / 2,
        static_cast<int>(std::ceil(60.0 * framesPerSecond / options.minTempo)));

    double bestScore = 0.0;
    int bestLag = 0;
    double totalScore = 0.0;

    for (int lag = minLag; lag <= maxLag; ++lag) {
        double score = 0.0;
        for (int i = lag; i < static_cast<int>(onsetEnvelope.size()); ++i) {
            score += onsetEnvelope[i] * onsetEnvelope[i - lag];
        }
        score /= std::max(1, static_cast<int>(onsetEnvelope.size()) - lag);
        totalScore += score;

        if (score > bestScore) {
            bestScore = score;
            bestLag = lag;
        }
    }

    if (bestLag <= 0 || totalScore <= 0.0) {
        confidence = 0.0;
        return 0.0;
    }

    confidence = std::clamp(bestScore / (totalScore / std::max(1, maxLag - minLag + 1)), 0.0, 3.0) / 3.0;
    return 60.0 * framesPerSecond / bestLag;
}

static AnalysisResult analyzeSamples(const std::vector<float>& samples, const Options& options) {
    AnalysisResult result;
    result.backend = "builtin";
    result.duration = static_cast<double>(samples.size()) / options.sampleRate;

    int frameCount = 0;
    if (static_cast<int>(samples.size()) > options.fftSize) {
        frameCount = 1 + (static_cast<int>(samples.size()) - options.fftSize) / options.hopSize;
    }
    if (frameCount <= 2) {
        return result;
    }

    std::vector<double> window = makeHannWindow(options.fftSize);
    std::vector<double> allFlux(frameCount, 0.0);
    std::vector<double> kickFlux(frameCount, 0.0);
    std::vector<double> snareFlux(frameCount, 0.0);
    std::vector<double> hatFlux(frameCount, 0.0);

    std::vector<double> previousMagnitude(options.fftSize / 2, 0.0);

    int kickBegin = frequencyToBin(20.0, options.fftSize, options.sampleRate);
    int kickEnd = frequencyToBin(180.0, options.fftSize, options.sampleRate);
    int snareBegin = frequencyToBin(180.0, options.fftSize, options.sampleRate);
    int snareEnd = frequencyToBin(4000.0, options.fftSize, options.sampleRate);
    int hatBegin = frequencyToBin(4000.0, options.fftSize, options.sampleRate);
    int hatEnd = frequencyToBin(12000.0, options.fftSize, options.sampleRate);

    std::vector<std::complex<double>> frame(options.fftSize);

    for (int frameIndex = 0; frameIndex < frameCount; ++frameIndex) {
        int sampleStart = frameIndex * options.hopSize;
        for (int i = 0; i < options.fftSize; ++i) {
            frame[i] = std::complex<double>(samples[sampleStart + i] * window[i], 0.0);
        }

        fft(frame);

        std::vector<double> magnitude(options.fftSize / 2);
        for (int bin = 0; bin < options.fftSize / 2; ++bin) {
            magnitude[bin] = std::log1p(std::abs(frame[bin]));
        }

        if (frameIndex > 0) {
            for (int bin = 1; bin < options.fftSize / 2; ++bin) {
                double diff = magnitude[bin] - previousMagnitude[bin];
                if (diff <= 0.0) {
                    continue;
                }

                allFlux[frameIndex] += diff;
                if (bin >= kickBegin && bin <= kickEnd) {
                    kickFlux[frameIndex] += diff;
                } else if (bin >= snareBegin && bin <= snareEnd) {
                    snareFlux[frameIndex] += diff;
                } else if (bin >= hatBegin && bin <= hatEnd) {
                    hatFlux[frameIndex] += diff;
                }
            }
        }

        previousMagnitude = std::move(magnitude);
    }

    double maxFlux = *std::max_element(allFlux.begin(), allFlux.end());
    if (maxFlux > 0.0) {
        for (double& value : allFlux) {
            value /= maxFlux;
        }
        for (double& value : kickFlux) {
            value /= maxFlux;
        }
        for (double& value : snareFlux) {
            value /= maxFlux;
        }
        for (double& value : hatFlux) {
            value /= maxFlux;
        }
    }

    int thresholdRadius = std::max(4, static_cast<int>(std::round(0.22 * options.sampleRate / options.hopSize)));
    int minFrameDistance = std::max(1, static_cast<int>(std::round(options.minInterval * options.sampleRate / options.hopSize)));
    int lastOnsetFrame = -minFrameDistance;

    for (int i = 1; i < frameCount - 1; ++i) {
        double mean = localMean(allFlux, i, thresholdRadius);
        double stddev = localStdDev(allFlux, i, thresholdRadius, mean);
        double gate = mean + options.threshold * stddev;

        bool localMax = allFlux[i] >= allFlux[i - 1] && allFlux[i] > allFlux[i + 1];
        bool farEnough = i - lastOnsetFrame >= minFrameDistance;
        if (!localMax || !farEnough || allFlux[i] <= gate || allFlux[i] < 0.025) {
            continue;
        }

        Onset onset;
        onset.time = static_cast<double>(i * options.hopSize) / options.sampleRate;
        onset.strength = allFlux[i];
        onset.confidence = std::clamp((allFlux[i] - mean) / (stddev * 4.0 + 1e-6), 0.0, 1.0);
        onset.band = classifyBand(kickFlux[i], snareFlux[i], hatFlux[i]);
        result.onsets.push_back(onset);
        lastOnsetFrame = i;
    }

    result.bpm = estimateTempo(allFlux, options, result.confidence);

    double beatMinInterval = result.bpm > 0.0 ? 60.0 / result.bpm * 0.65 : 0.22;
    double lastBeatTime = -beatMinInterval;
    for (const Onset& onset : result.onsets) {
        if (onset.time - lastBeatTime >= beatMinInterval && onset.confidence >= 0.18) {
            result.beats.push_back(onset.time);
            lastBeatTime = onset.time;
        }
    }

    return result;
}

static AnalysisResult analyzeSamplesWithAubio(const std::vector<float>& samples, const Options& options) {
    AnalysisResult result;
    result.backend = "aubio";
    result.duration = static_cast<double>(samples.size()) / options.sampleRate;

    aubio_tempo_t* tempo = new_aubio_tempo("default",
        static_cast<uint_t>(options.fftSize),
        static_cast<uint_t>(options.hopSize),
        static_cast<uint_t>(options.sampleRate));
    aubio_onset_t* onset = new_aubio_onset("specflux",
        static_cast<uint_t>(options.fftSize),
        static_cast<uint_t>(options.hopSize),
        static_cast<uint_t>(options.sampleRate));
    fvec_t* input = new_fvec(static_cast<uint_t>(options.hopSize));
    fvec_t* tempoOutput = new_fvec(1);
    fvec_t* onsetOutput = new_fvec(1);

    if (!tempo || !onset || !input || !tempoOutput || !onsetOutput) {
        if (tempo) {
            del_aubio_tempo(tempo);
        }
        if (onset) {
            del_aubio_onset(onset);
        }
        if (input) {
            del_fvec(input);
        }
        if (tempoOutput) {
            del_fvec(tempoOutput);
        }
        if (onsetOutput) {
            del_fvec(onsetOutput);
        }
        return result;
    }

    aubio_tempo_set_silence(tempo, -70.0f);
    aubio_onset_set_silence(onset, -70.0f);
    aubio_onset_set_threshold(onset, static_cast<smpl_t>(options.aubioThreshold));
    aubio_onset_set_minioi_s(onset, static_cast<smpl_t>(options.minInterval));

    double lastBeatTime = -1.0;
    double lastOnsetTime = -1.0;
    size_t frameCount = (samples.size() + options.hopSize - 1) / options.hopSize;

    for (size_t frameIndex = 0; frameIndex < frameCount; ++frameIndex) {
        size_t sampleStart = frameIndex * options.hopSize;
        for (int i = 0; i < options.hopSize; ++i) {
            size_t sampleIndex = sampleStart + i;
            input->data[i] = sampleIndex < samples.size() ? samples[sampleIndex] : 0.0f;
        }

        aubio_tempo_do(tempo, input, tempoOutput);
        if (tempoOutput->data[0] != 0.0f) {
            double beatTime = aubio_tempo_get_last_s(tempo);
            if (beatTime > 0.0 && beatTime - lastBeatTime > 0.001) {
                result.beats.push_back(beatTime);
                lastBeatTime = beatTime;
            }
        }

        aubio_onset_do(onset, input, onsetOutput);
        if (onsetOutput->data[0] != 0.0f) {
            double onsetTime = aubio_onset_get_last_s(onset);
            if (onsetTime > 0.0 && onsetTime - lastOnsetTime >= options.minInterval * 0.5) {
                Onset item;
                item.time = onsetTime;
                item.strength = std::max(0.0f, aubio_onset_get_descriptor(onset));
                item.confidence = std::max(0.0f, aubio_onset_get_thresholded_descriptor(onset));
                item.band = "aubio";
                result.onsets.push_back(item);
                lastOnsetTime = onsetTime;
            }
        }
    }

    result.bpm = aubio_tempo_get_bpm(tempo);
    result.confidence = aubio_tempo_get_confidence(tempo);

    double maxStrength = 0.0;
    double maxConfidence = 0.0;
    for (const Onset& item : result.onsets) {
        maxStrength = std::max(maxStrength, item.strength);
        maxConfidence = std::max(maxConfidence, item.confidence);
    }
    for (Onset& item : result.onsets) {
        if (maxStrength > 0.0) {
            item.strength /= maxStrength;
        }
        if (maxConfidence > 0.0) {
            item.confidence = std::clamp(item.confidence / maxConfidence, 0.0, 1.0);
        } else {
            item.confidence = item.strength;
        }
    }

    del_fvec(onsetOutput);
    del_fvec(tempoOutput);
    del_fvec(input);
    del_aubio_onset(onset);
    del_aubio_tempo(tempo);

    return result;
}

static std::string escapeJson(const std::string& text) {
    std::ostringstream out;
    for (char ch : text) {
        switch (ch) {
        case '\\':
            out << "\\\\";
            break;
        case '"':
            out << "\\\"";
            break;
        case '\n':
            out << "\\n";
            break;
        case '\r':
            out << "\\r";
            break;
        case '\t':
            out << "\\t";
            break;
        default:
            out << ch;
            break;
        }
    }
    return out.str();
}

static void indent(std::ostringstream& out, bool pretty, int depth) {
    if (!pretty) {
        return;
    }
    out << "\n";
    for (int i = 0; i < depth; ++i) {
        out << "  ";
    }
}

static std::string toJson(const AnalysisResult& result, const Options& options, double elapsedMs) {
    bool pretty = options.pretty;
    std::ostringstream out;
    out << std::fixed << std::setprecision(6);
    out << "{";
    indent(out, pretty, 1);
    out << "\"schema_version\":1,";
    indent(out, pretty, 1);
    out << "\"input\":\"" << escapeJson(toUtf8(options.inputPath)) << "\",";
    indent(out, pretty, 1);
    out << "\"backend\":\"" << result.backend << "\",";
    indent(out, pretty, 1);
    out << "\"sample_rate\":" << options.sampleRate << ",";
    indent(out, pretty, 1);
    out << "\"duration\":" << result.duration << ",";
    indent(out, pretty, 1);
    out << "\"analysis_ms\":" << elapsedMs << ",";
    indent(out, pretty, 1);
    out << "\"tempo\":{";
    indent(out, pretty, 2);
    out << "\"bpm\":" << result.bpm << ",";
    indent(out, pretty, 2);
    out << "\"confidence\":" << result.confidence;
    indent(out, pretty, 1);
    out << "},";
    indent(out, pretty, 1);
    out << "\"beats\":[";
    for (size_t i = 0; i < result.beats.size(); ++i) {
        if (i > 0) {
            out << ",";
        }
        indent(out, pretty, 2);
        out << result.beats[i];
    }
    if (!result.beats.empty()) {
        indent(out, pretty, 1);
    }
    out << "],";
    indent(out, pretty, 1);
    out << "\"onsets\":[";
    for (size_t i = 0; i < result.onsets.size(); ++i) {
        const Onset& onset = result.onsets[i];
        if (i > 0) {
            out << ",";
        }
        indent(out, pretty, 2);
        out << "{";
        if (pretty) {
            indent(out, pretty, 3);
        }
        out << "\"time\":" << onset.time << ",";
        if (pretty) {
            indent(out, pretty, 3);
        }
        out << "\"strength\":" << onset.strength << ",";
        if (pretty) {
            indent(out, pretty, 3);
        }
        out << "\"confidence\":" << onset.confidence << ",";
        if (pretty) {
            indent(out, pretty, 3);
        }
        out << "\"band\":\"" << onset.band << "\"";
        if (pretty) {
            indent(out, pretty, 2);
        }
        out << "}";
    }
    if (!result.onsets.empty()) {
        indent(out, pretty, 1);
    }
    out << "]";
    indent(out, pretty, 0);
    out << "}";
    if (pretty) {
        out << "\n";
    }
    return out.str();
}

static std::string toJson(const RunResult& result, const Options& options, double elapsedMs) {
    if (result.hasAubio && !result.hasBuiltin) {
        return toJson(result.aubio, options, elapsedMs);
    }
    if (result.hasBuiltin && !result.hasAubio) {
        return toJson(result.builtin, options, elapsedMs);
    }

    bool pretty = options.pretty;
    std::ostringstream out;
    out << std::fixed << std::setprecision(6);
    out << "{";
    indent(out, pretty, 1);
    out << "\"schema_version\":1,";
    indent(out, pretty, 1);
    out << "\"input\":\"" << escapeJson(toUtf8(options.inputPath)) << "\",";
    indent(out, pretty, 1);
    out << "\"backend\":\"both\",";
    indent(out, pretty, 1);
    out << "\"sample_rate\":" << options.sampleRate << ",";
    indent(out, pretty, 1);
    out << "\"duration\":" << (result.hasAubio ? result.aubio.duration : result.builtin.duration) << ",";
    indent(out, pretty, 1);
    out << "\"analysis_ms\":" << elapsedMs << ",";
    indent(out, pretty, 1);
    out << "\"builtin\":" << toJson(result.builtin, options, elapsedMs) << ",";
    indent(out, pretty, 1);
    out << "\"aubio\":" << toJson(result.aubio, options, elapsedMs);
    indent(out, pretty, 0);
    out << "}";
    if (pretty) {
        out << "\n";
    }
    return out.str();
}

static bool writeTextFile(const std::wstring& path, const std::string& text) {
    std::ofstream file(fs::path(path), std::ios::binary);
    if (!file.is_open()) {
        return false;
    }
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    return file.good();
}

int wmain(int argc, wchar_t* argv[]) {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
#endif

    auto options = parseOptions(argc, argv);
    if (!options) {
        printUsage();
        return 2;
    }

    auto start = std::chrono::steady_clock::now();
    auto samples = decodeAudioWithFfmpeg(*options);
    if (!samples) {
        return 1;
    }

    RunResult result;
    if (options->backend == BackendMode::Builtin || options->backend == BackendMode::Both) {
        result.builtin = analyzeSamples(*samples, *options);
        result.hasBuiltin = true;
    }
    if (options->backend == BackendMode::Aubio || options->backend == BackendMode::Both) {
        result.aubio = analyzeSamplesWithAubio(*samples, *options);
        result.hasAubio = true;
    }

    auto end = std::chrono::steady_clock::now();
    double elapsedMs = std::chrono::duration<double, std::milli>(end - start).count();
    std::string json = toJson(result, *options, elapsedMs);

    if (!options->outputPath.empty()) {
        if (!writeTextFile(options->outputPath, json)) {
            std::wcerr << L"Failed to write output: " << options->outputPath << L"\n";
            return 1;
        }
    } else {
        std::cout << json;
    }

    return 0;
}
