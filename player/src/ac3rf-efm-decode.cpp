// Copyright 2025-2026 Staffan Ulfberg
// This file is licensed under the provisions of the GNU General Public License v3 or later (see gpl-3.0.txt)

#include <cstdint>
#include <sys/fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <iostream>
#include <fstream>
#include <functional>
#include <filesystem>
#include <format>
#include <charconv>
#include <ranges>

#ifdef _WIN32
#  include <io.h>
#  define fsync _commit
#endif
#ifndef O_BINARY
#  define O_BINARY 0
#endif

#include "logging/StreamLogger.h"
#include "input/InputReader.h"
#include "input/InputReaderFactory.h"
#include "ac3/Ac3Decoder.h"
#include "ac3/Ac3RfDemodulator.h"
#include "analog/AnalogAudioDemodulator.h"
#include "analog/CxExpander.h"
#include <algorithm>
#include <vector>
#include <cmath>
#include <cassert>
#include "efm/EfmDemodulator.h"
#include "efm/EfmDecoder.h"
#include "efm/CdGraphics.h"

// The vendored stb_image_write uses sprintf() in its HDR writer (never called
// here); macOS deprecates it
#define STB_IMAGE_WRITE_IMPLEMENTATION
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif
#include "stb_image_write.h"
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
#include "efm/TwoChannelSample.h"
#include "efm/EfmPcmProcessor.h"
#include "CliOptions.h"
#include "Version.h"

enum Operation {
    Ac3,
    Analog,
    Efm,
    EfmRf,
    EfmTValues,
    Resample,
};

// The subcode dump of --subcode-filename: the decoder writes a line per Q
// frame to the file while decoding, and the summary of what it read ends the
// file and goes to the log
struct SubcodeDump {
    FILE *file = nullptr;
    explicit SubcodeDump(const std::optional<std::string> &filename) {
        if (filename && !(file = fopen(filename->c_str(), "w")))
            throw std::runtime_error(std::format("Unable to open subcode file {}: {}", *filename, strerror(errno)));
    }
    ~SubcodeDump() {
        if (file)
            fclose(file);
    }
    void finish(Logger &logger, const EfmDecoder &decoder) const {
        for (const auto &line : decoder.subcode().summary()) {
            logger.info(eAudio, line);
            if (file)
                fprintf(file, "%s\n", line.c_str());
        }
    }
};

// The graphics dump of --graphics-filename: the CD+G screen the subcode's
// graphics packs draw (karaoke CD+G, a laserdisc's LD-G subtitles), written
// as a PNG whenever it has changed and then stood still for half a second,
// or has been changing for five seconds, with an index of the files written
// and an ffconcat script (the blank screen at time zero first, each file
// shown until the next) that ffmpeg turns into a movie on the audio's
// timeline
struct GraphicsDump {
    static constexpr int64_t c_settle_frames = 7350 / 2, c_continuous_frames = 5 * 7350;
    std::string prefix;
    FILE *index = nullptr;
    uint64_t written_version = 0;
    int64_t written_frame = -1;
    int count = 0;
    int64_t last_frame = 0;                             // the EFM frame count of the last block seen
    std::vector<std::pair<double, std::string>> frames; // time, file name

    explicit GraphicsDump(const std::optional<std::string> &filename) {
        if (!filename)
            return;
        prefix = *filename;
        const std::string index_name = prefix + ".txt";
        if (!(index = fopen(index_name.c_str(), "w")))
            throw std::runtime_error(std::format("Unable to open graphics index file {}: {}", index_name, strerror(errno)));
    }
    ~GraphicsDump() {
        if (index)
            fclose(index);
    }
    void attach(EfmDecoder &decoder) {
        if (index)
            decoder.subcode().setBlockObserver([this, &decoder](int64_t efm_frame) { onBlock(decoder, efm_frame, false); });
    }
    void onBlock(const EfmDecoder &decoder, int64_t efm_frame, bool final) {
        const auto &sc = decoder.subcode();
        const auto &screen = sc.graphicsScreen();
        last_frame = std::max(last_frame, efm_frame);
        if (written_frame < 0) // the blank screen at time zero, the movie's first frame
            write(screen, 0, sc.graphics().last_change_frame);
        if (screen.version() == written_version)
            return;
        const int64_t since_change = efm_frame - sc.graphics().last_change_frame;
        const int64_t since_written = written_frame < 0 ? INT64_MAX : efm_frame - written_frame;
        if (!final && since_change < c_settle_frames && since_written < c_continuous_frames)
            return;
        write(screen, efm_frame, sc.graphics().last_change_frame);
    }
    void write(const CdGraphics &screen, int64_t efm_frame, int64_t last_change_frame) {
        const std::string name = std::format("{}-{:04d}-{:09.3f}.png", prefix, count++, efm_frame / 7350.0);
        const auto rgba = screen.renderRgba();
        if (!stbi_write_png(name.c_str(), CdGraphics::c_width, CdGraphics::c_height, 4, rgba.data(), CdGraphics::c_width * 4))
            throw std::runtime_error(std::format("Unable to write {}", name));
        fprintf(index, "%9.3f %s (%lld packs drawn, changed at %.3f s)\n", efm_frame / 7350.0, name.c_str(),
                (long long)screen.packsApplied(), std::max<int64_t>(last_change_frame, 0) / 7350.0);
        frames.emplace_back(efm_frame / 7350.0, name);
        written_version = screen.version();
        written_frame = efm_frame;
    }
    void finish(Logger &logger, const EfmDecoder &decoder) {
        if (!index)
            return;
        const int64_t end_frame = last_frame;
        onBlock(decoder, end_frame, true);
        // The ffconcat script: each screen shown until the next, the last to
        // the end of the stream; the file names relative to the script's
        // directory, where ffmpeg looks for them
        const std::string script_name = prefix + ".ffconcat";
        FILE *script = fopen(script_name.c_str(), "w");
        if (!script)
            throw std::runtime_error(std::format("Unable to open {}: {}", script_name, strerror(errno)));
        fprintf(script, "ffconcat version 1.0\n");
        for (size_t i = 0; i < frames.size(); i++) {
            const double next = i + 1 < frames.size() ? frames[i + 1].first : end_frame / 7350.0;
            fprintf(script, "file '%s'\nduration %.6f\n", std::filesystem::path(frames[i].second).filename().c_str(),
                    std::max(next - frames[i].first, 1.0 / 75));
        }
        fclose(script);
        logger.info(eAudio, std::format("Graphics: {} screen{} written as {}-NNNN-<seconds>.png, the blank start included; "
                                        "ffmpeg -i {} makes a movie of them", count, count == 1 ? "" : "s", prefix, script_name));
    }
};

void processFile(Logger &logger, Operation input_type,
    double initial_seek_seconds, std::optional<double> duration_seconds,
    double input_sample_frequency,
    std::unique_ptr<InputReader> reader, uint32_t block_size, int out_fd, bool use_simd,
    std::optional<int> efm_log2_decimation_opt,
    int efm_adaptive_filter_size, std::optional<std::string> efm_retiming_debug_filename,
    std::optional<std::string> efm_t_values_output_filename, std::optional<std::string> efm_circ_debug_filename,
    std::optional<std::string> efm_subcode_filename,
    std::optional<std::string> efm_graphics_filename, uint16_t efm_graphics_channels,
    std::optional<std::string> efm_symbol_debug_filename, TimingRecovery::RateSource efm_rate_source,
    DecodingStrategy efm_c1_strategy, int efm_c1_gate_rank, std::optional<std::string> concealment_debug_filename,
    float efm_test_noise,
    ErasureConcealer::ConcealmentImplementation concealment_impl,
    double target_sample_frequency, bool analog_cx, double analog_output_frequency) {

    reader->initialize();
    if (initial_seek_seconds != 0 && !reader->seek((int64_t)(input_sample_frequency * initial_seek_seconds)))
        throw std::runtime_error(std::format("Cannot seek to {} s in the input", initial_seek_seconds));
    auto *input_buffer = new float[block_size];

    switch (input_type) {
        case Efm:
        case EfmRf: {
            logger.info(eApplication,
                std::format("Processing EFM using input sample frequency {} MHz", input_sample_frequency / 1e6));
            if (input_sample_frequency < 4.3218e6)
                throw std::runtime_error("Efm input sample frequency must be at least 4.3218 MHz");

            int efm_log2_decimation = efm_log2_decimation_opt.value_or(EfmDemodulator::defaultLog2Decimation(input_sample_frequency));

            EfmDemodulator efm_demodulator(logger, input_sample_frequency, reader->block_size(), use_simd,
                input_type == EfmRf, efm_log2_decimation, efm_adaptive_filter_size, efm_retiming_debug_filename);
            efm_demodulator.setRateSource(efm_rate_source);
            efm_demodulator.setTestNoise(efm_test_noise);
            EfmDecoder efm_decoder(logger, efm_circ_debug_filename, efm_t_values_output_filename, efm_c1_strategy, efm_c1_gate_rank);
            if (efm_symbol_debug_filename)
                efm_decoder.setSymbolDebugFilename(*efm_symbol_debug_filename);
            SubcodeDump subcode_dump(efm_subcode_filename);
            efm_decoder.subcode().setDumpFile(subcode_dump.file);
            GraphicsDump graphics_dump(efm_graphics_filename);
            graphics_dump.attach(efm_decoder);
            efm_decoder.subcode().graphicsScreen().setChannels(efm_graphics_channels);
            EfmPcmProcessor efm_pcm_processor(logger, concealment_impl, concealment_debug_filename);

            std::vector<float> reclocked_data;
            double processed_time = 0.0;
            double prev_processed_time = 0.0;

            while (reader->readFloats(input_buffer) == reader->block_size() &&
                (!duration_seconds.has_value() || processed_time < duration_seconds.value())) {

                efm_demodulator.demodulate(input_buffer, reclocked_data);

                processed_time += block_size / input_sample_frequency;
                bool log_now = (int)processed_time > (int)prev_processed_time;
                std::vector<TwoChannelSampleWithErasureFlags> decoded_samples = efm_decoder.decode(reclocked_data, log_now);
                if (log_now) {
                    fsync(out_fd);
                    logger.sync();
                    prev_processed_time = processed_time;
                }
                std::vector<TwoChannelSample> output = efm_pcm_processor.processSamples(decoded_samples, efm_decoder.preEmphasis());

                if (write(out_fd, output.data(), output.size() * sizeof(TwoChannelSample)) == -1)
                    throw std::runtime_error(std::format("Error writing to output: {}", strerror(errno)));
            }
            logger.info(eAudio, efm_decoder.reedSolomonStatistics());
            logger.info(eAudio, efm_pcm_processor.statistics());
            subcode_dump.finish(logger, efm_decoder);
            graphics_dump.finish(logger, efm_decoder);
            break;
        }

        case EfmTValues: {
            logger.info(eApplication, "Processing EFM t-values");

            EfmDecoder efm_decoder(logger, efm_circ_debug_filename, efm_t_values_output_filename, efm_c1_strategy, efm_c1_gate_rank);
            if (efm_symbol_debug_filename)
                efm_decoder.setSymbolDebugFilename(*efm_symbol_debug_filename);
            SubcodeDump subcode_dump(efm_subcode_filename);
            efm_decoder.subcode().setDumpFile(subcode_dump.file);
            GraphicsDump graphics_dump(efm_graphics_filename);
            graphics_dump.attach(efm_decoder);
            efm_decoder.subcode().graphicsScreen().setChannels(efm_graphics_channels);
            EfmPcmProcessor efm_pcm_processor(logger, concealment_impl, concealment_debug_filename);

            // Reading floats is "wrong" but this is a very unusual use case, so whatever makes the shortest code
            std::vector<float> reclocked_data;
            int processed_input_blocks = 0;
            float data = 1.f;
            while (reader->readFloats(input_buffer) == reader->block_size()) {
                reclocked_data.clear();
                for (int i = 0; i < block_size; i++) {
                    data *= -1.f;
                    for (int j = 0; j < (int)input_buffer[i]; j++)
                        reclocked_data.push_back(data);
                }

                processed_input_blocks++;
                std::vector<TwoChannelSampleWithErasureFlags> output_with_erasures =
                    efm_decoder.decode(reclocked_data, processed_input_blocks % (int)(input_sample_frequency / block_size) == 0);

                std::vector<TwoChannelSample> output = efm_pcm_processor.processSamples(output_with_erasures, efm_decoder.preEmphasis());

                if (write(out_fd, output.data(), output.size() * sizeof(TwoChannelSample)) == -1)
                    throw std::runtime_error(std::format("Error writing to output: {}", strerror(errno)));
            }
            logger.info(eAudio, efm_decoder.reedSolomonStatistics());
            logger.info(eAudio, efm_pcm_processor.statistics());
            subcode_dump.finish(logger, efm_decoder);
            graphics_dump.finish(logger, efm_decoder);
            break;
        }

        case Ac3: {
            logger.info(eApplication,
                std::format("Processing AC3 using input sample frequency {} MHz", input_sample_frequency / 1e6));

            Ac3RfDemodulator ac3Demodulator(logger, input_sample_frequency, reader->block_size(), use_simd);
            Ac3Decoder ac3Decoder(logger);

            int processed_input_blocks = 0;
            while (reader->readFloats(input_buffer) == reader->block_size() &&
                (!duration_seconds.has_value() || processed_input_blocks < duration_seconds.value() * input_sample_frequency / block_size)) {

                for (auto output: ac3Decoder.decodeSymbols(ac3Demodulator.demodulateToSymbols(input_buffer, reader->block_size())))
                    if (write(out_fd, output.data(), output.size()) == -1)
                        throw std::runtime_error(std::format("Error writing to output: {}", strerror(errno)));

                processed_input_blocks++;
            }
            logger.info(eAudio, ac3Decoder.reedSolomonStatistics());
            break;
        }

        case Analog: {
            logger.info(eApplication, std::format(
                "Processing analog audio using input sample frequency {} MHz, output rate {} Hz, CX {}",
                input_sample_frequency / 1e6, analog_output_frequency, analog_cx ? "on" : "off"));

            AnalogAudioDemodulator analog_demodulator(logger, input_sample_frequency, (int)reader->block_size(),
                analog_output_frequency, use_simd);
            CxExpander cx_expander(analog_output_frequency);

            std::vector<TwoChannelFloatSample> demodulated;
            std::vector<TwoChannelSample> output;
            double processed_time = 0.0;
            bool squelch_logged[2] = {false, false};
            while (reader->readFloats(input_buffer) == reader->block_size() &&
                (!duration_seconds.has_value() || processed_time < duration_seconds.value())) {

                demodulated.clear();
                analog_demodulator.demodulate(input_buffer, demodulated);
                processed_time += block_size / input_sample_frequency;
                output.clear();
                constexpr float scale = 32767.0f * AnalogAudioDemodulator::c_output_level;
                for (const auto &s : demodulated) {
                    float left = s.samples[0], right = s.samples[1];
                    cx_expander.process(left, right, analog_cx);
                    output.push_back({{(int16_t)std::clamp(left * scale, -32768.0f, 32767.0f),
                                       (int16_t)std::clamp(right * scale, -32768.0f, 32767.0f)}});
                }

                for (int c = 0; c < 2; c++) {
                    if (analog_demodulator.squelched(c) != squelch_logged[c]) {
                        squelch_logged[c] = analog_demodulator.squelched(c);
                        logger.info(eAudio, std::format("{} channel {} at {:.2f} s",
                            c == 0 ? "Left" : "Right", squelch_logged[c] ? "squelched" : "active", processed_time));
                    }
                }

                if (write(out_fd, output.data(), output.size() * sizeof(TwoChannelSample)) == -1)
                    throw std::runtime_error(std::format("Error writing to output: {}", strerror(errno)));
            }
            break;
        }

        case Resample: {
            logger.info(eApplication,
                std::format("Resampling input at {} MHz to {} MHz", input_sample_frequency / 1e6, target_sample_frequency / 1e6));
            FractionalResampler resampler(block_size);
            double step_size = input_sample_frequency / target_sample_frequency;
            // Upsampling makes more output than input per block (a block
            // of 40 MHz samples gives 1.56 blocks at 62.5 MHz): size the
            // output for it, plus one for the step's rounding
            std::vector<uint8_t> samples((size_t)std::ceil(block_size / step_size) + 1);
            // The reader hands out the file's own codes; the output is
            // unsigned 8-bit, so rescale by the width and offset the sign
            const float scale = std::ldexp(1.f, 8 - reader->bitsPerSample());
            const float offset = reader->signedSamples() ? 128.f : 0.f;
            float s;
            while (reader->readFloats(input_buffer) == reader->block_size()) {
                resampler.updateInput(input_buffer);
                size_t i = 0;
                while (resampler.advanceTimeAndResample(step_size, s)) {
                    assert(i < samples.size());
                    samples[i++] = (uint8_t)std::clamp(std::lround(s * scale + offset), 0L, 255L);
                }
                if (write(out_fd, samples.data(), i) == -1)
                    throw std::runtime_error(std::format("Error writing to output: {}", strerror(errno)));
            }
            break;
        }
    }

    delete[] input_buffer;
}

int main(int argc, char *argv[]) {
    auto log_selection = StreamLogger::c_log_warn;
    std::optional<InputFormat> input_format_option = std::nullopt;
    double input_sample_frequency = 40e6;
    double target_sample_frequency = -1;
    int out_fd = STDOUT_FILENO;
    bool force_stdout = false;
    std::ostream *log_stream = &std::cerr;
    uint32_t block_size = 1024 * 1024;
    bool use_simd = FirFilterStage::simdSupported();
    Operation operation = Ac3;
    double initial_seek_seconds = 0;
    std::optional<double> duration_seconds = std::nullopt;
    std::optional<int> efm_log2_decimation = std::nullopt;
    int efm_adaptive_filter_size = 31;
    std::optional<std::string> efm_retiming_debug_filename = std::nullopt;
    std::optional<std::string> efm_t_values_output_filename = std::nullopt;
    std::optional<std::string> efm_circ_debug_filename = std::nullopt;
    std::optional<std::string> efm_subcode_filename = std::nullopt;
    std::optional<std::string> efm_graphics_filename = std::nullopt;
    uint16_t efm_graphics_channels = 0xffff;
    std::optional<std::string> efm_symbol_debug_filename = std::nullopt;
    TimingRecovery::RateSource efm_rate_source = TimingRecovery::RateSource::eSync;
    DecodingStrategy efm_c1_strategy = RS_C1;
    int efm_c1_gate_rank = 8;
    float efm_test_noise = 0;
    std::optional<std::string> concealment_debug_filename = std::nullopt;
    ErasureConcealer::ConcealmentImplementation concealment_impl = ErasureConcealer::AutoregressiveModel;
    bool analog_cx = false;
    constexpr double analog_output_frequency = 48000;
    bool did_show_help_or_version = false;

    const std::vector<std::string> args(argv + 1, argv + argc);
    auto it = args.cbegin();

    CliOptions options;

    auto usage = [&options] (std::ostream &out, int status) -> void {
        options.printHelp(out, "ac3rf-efm-decode [options] [<input_file> ...]");
        out << "\nInput is read from stdin when no file is given (or when the file is named \"-\"),\n"
               "and the output is written to stdout unless --output-filename says otherwise.\n"
               "Several input files can be given, with options in between; each one is decoded\n"
               "with the options in effect where it appears.  An argument starting with ! is\n"
               "ignored, which is practical for disabling an option in a saved command line.\n";
        exit(status);
    };

    options.section("Modes:");
    options.flag("--ac3", "Decode AC3-RF surround audio (the default)", [&] () -> void {
        operation = Ac3;
    });
    options.flag("--analog", "Decode the analog FM stereo audio from an NTSC RF capture; the output "
                             "is 16-bit stereo PCM at 48 kHz", [&] () -> void {
        operation = Analog;
    });
    options.flag("--efm", "Decode EFM audio from a baseband capture, as taken from the EFM output "
                          "of some players", [&] () -> void {
        operation = Efm;
    });
    options.flag("--efm-rf", "Decode EFM audio from a laserdisc RF capture (a 1.7 MHz lowpass and the "
                             "player's EFM equalizer first; a CD's RF is already equalized, use --efm)", [&] () -> void {
        operation = EfmRf;
    });
    options.flag("--efm-t-values", "Decode ld-decode EFM t-values, the run lengths between NRZI "
                                   "transitions (implies --input-format u8)", [&] () -> void {
        input_format_option = std::make_optional(eUint8);
        operation = EfmTValues;
        // One byte per T value, about a million per second of audio: the
        // default block of a million left anything shorter unread (a partial
        // block at the end is dropped), so take them in small steps
        block_size = 4096;
    });
    options.option("--resample", "HZ", "Resample the input to HZ and write it as raw u8; no audio "
                                       "is decoded", [&] () -> void {
        target_sample_frequency = stod(*(it++));
        operation = Resample;
    });

    options.section("Input options:");
    options.option("--input-format", "FMT",
                   "Input sample type: u8, s8, u16, s16, u16be, s16be, lds, flac, ldf "
                   "(default: from the filename extension; required for stdin)", [&] () -> void {
        input_format_option = inputFormatFromString(*(it++));
    });
    options.option("--sample-freq", "HZ",
                   "Input sample rate, written as 40e6 rather than 40 (default 40e6)", [&] () -> void {
        input_sample_frequency = stod(*(it++));
    });
    options.option("--seek", "SECONDS", "Skip this much input before decoding", [&] () -> void {
        initial_seek_seconds = stod(*(it++));
    });
    options.option("--duration", "SECONDS", "Stop after decoding this much audio", [&] () -> void {
        duration_seconds = stod(*(it++));
    });

    options.section("Decoding options:");
    options.option("--decimation", "N",
                   "Log2 of the decimation applied before EFM decoding (default: the most that "
                   "keeps the rate before the fractional resampler above 8 MHz)", [&] () -> void {
        efm_log2_decimation = stoi(*(it++));
        if (efm_log2_decimation < 0)
            throw std::runtime_error("Invalid decimation specification");
    });
    options.option("--adaptive-filter-size", "N",
                   "Adaptive FIR filter size for the EFM signal (default 31, 0 disables it).  Short "
                   "filters cannot correct a poorly equalized eye (an old player, a CD's RF); "
                   "sizes between 5 and 23 adapt noisily and did worse than both ends on good discs", [&] () -> void {
        efm_adaptive_filter_size = stoi(*(it++));
        if (efm_adaptive_filter_size < 0 || efm_adaptive_filter_size > 255)
            throw std::runtime_error("Invalid adaptive filter size");
    });
    options.flag("--simd", "Use SIMD (AVX/NEON) FIR filtering, which is the default where the CPU "
                           "supports it", [&] () -> void {
        use_simd = true;
    });
    options.flag("--no-simd", "Do not use SIMD FIR filtering", [&] () -> void {
        use_simd = false;
    });
    options.option("--error-concealment", "MODE",
                   "Erasure concealment: none, repeat (previous sample), li (linear interpolation), "
                   "ar (autoregressive, the default), sar (slower, more advanced autoregressive)",
                   [&] () -> void {
        std::string concealment_impl_name = *(it++);
        if (concealment_impl_name == "none")
            concealment_impl = ErasureConcealer::None;
        else if (concealment_impl_name == "sar")
            concealment_impl = ErasureConcealer::SlowAutoregressiveModel;
        else if (concealment_impl_name == "ar")
            concealment_impl = ErasureConcealer::AutoregressiveModel;
        else if (concealment_impl_name == "li")
            concealment_impl = ErasureConcealer::LinearInterpolation;
        else if (concealment_impl_name == "repeat")
            concealment_impl = ErasureConcealer::RepeatingSample;
        else
            throw std::runtime_error("Invalid error concealment model");
    });
    options.flag("--cx", "Apply CX noise reduction expansion to the analog audio (an RF capture "
                         "carries no VBI decode here, so choose based on the disc)", [&] () -> void {
        analog_cx = true;
    });
    options.section("Output options:");
    options.option("--output-filename", "FILE",
                   "Write the decoded audio to FILE instead of stdout; \"-\" writes to stdout even "
                   "when it is a terminal", [&] () -> void {
        auto output_filename = *it++;
        if (out_fd != 1)
            close(out_fd);
        if (output_filename == "-") {
            out_fd = STDOUT_FILENO;
            force_stdout = true;
        } else {
            out_fd = open(output_filename.c_str(),
                O_WRONLY | O_TRUNC | O_CREAT | O_BINARY,
                S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH);
            if (out_fd == -1)
                throw std::runtime_error(std::format("Unable to open output file {}: {}", output_filename, strerror(errno)));
        }
    });
    options.section("Logging and debugging:");
    options.option("--log", "LEVEL", "Log verbosity: 0 off, 1 error, 2 warn (the default), 3 info, "
                                     "4 debug", [&] () -> void {
        int level_number = stod(*it++);
        std::map<LogCategoryFlags, LogPriority> level;
        switch (level_number) {
            case 0:
                level = StreamLogger::c_log_off;
                break;
            case 1:
                level = StreamLogger::c_log_error;
                break;
            case 2:
                level = StreamLogger::c_log_warn;
                break;
            case 3:
                level = StreamLogger::c_log_info;
                break;
            case 4:
                level = StreamLogger::c_log_all;
                break;
            default: throw std::runtime_error("Invalid log level");
        }
        log_selection = level;
    });
    options.option("--log-filename", "FILE", "Write the log to FILE instead of stderr", [&] () -> void {
        auto log_filename = *it++;
        if (log_stream != &std::cerr) {
            delete log_stream;
            log_stream = nullptr;
        }
        const auto file_stream = new std::ofstream(log_filename);
        if (!file_stream->good())
            throw std::runtime_error(std::format("Unable to open log file {}", log_filename));
        log_stream = file_stream;
    });
    options.option("--reclock-debug-filename", "FILE",
                   "Write the EFM timing recovery data to FILE as binary float pairs: the symbol "
                   "sample and the computed timing error", [&] () -> void {
        efm_retiming_debug_filename = *(it++);
    });
    options.option("--t-values-output-filename", "FILE",
                   "Write the EFM t-values to FILE, one unsigned byte per run length, in the same "
                   "format as ld-decode .efm files", [&] () -> void {
        efm_t_values_output_filename = *(it++);
    });
    options.option("--concealment-debug-filename", "FILE", "Write six int16 per output sample to FILE: the "
                                                            "decoded L/R, the concealed L/R and the erasure flags", [&] () -> void {
        concealment_debug_filename = *(it++);
    });
    options.option("--c1-strategy", "MODE", "How much the C1 Reed-Solomon stage may correct: c1 (default; one error "
                                            "or two erasures, otherwise the frame is erased), c2 (also three erasures "
                                            "and two errors), max (two errors, no erasure decoding) or gated (two "
                                            "errors, accepted only where the slicer was unsure, see --c1-gate).  "
                                            "Beyond c1 a wrong correction can slip through to C2", [&] () -> void {
        const std::string mode = *(it++);
        if (mode == "c1") efm_c1_strategy = RS_C1;
        else if (mode == "c2") efm_c1_strategy = RS_C2;
        else if (mode == "max") efm_c1_strategy = RS_MAX;
        else if (mode == "gated") efm_c1_strategy = RS_C1_GATED;
        else throw std::runtime_error("--c1-strategy must be c1, c2, max or gated");
    });
    options.option("--test-noise", "SIGMA", "Test aid: add white Gaussian noise with this standard deviation (input "
                                            "sample units; a 10-bit capture has an RF rms of roughly 80) before EFM "
                                            "demodulation, to degrade a clean capture reproducibly", [&] () -> void {
        efm_test_noise = stof(*(it++));
    });
    options.option("--c1-gate", "N", "With --c1-strategy gated: a two-error correction is accepted only if both "
                                     "corrected symbols rank among the N least reliable of the word's 32 (a "
                                     "single-error correction among the 2N least reliable); default 8", [&] () -> void {
        efm_c1_gate_rank = stoi(*(it++));
    });
    options.option("--efm-timing", "MODE", "Bit rate source of the EFM timing recovery: sync (default; the rate "
                                          "is measured from the frame sync spacing, the loop only steers the "
                                          "phase) or pll (the classic second-order loop, whose integrator can "
                                          "run away on noisy input)", [&] () -> void {
        const std::string mode = *(it++);
        if (mode == "sync") efm_rate_source = TimingRecovery::RateSource::eSync;
        else if (mode == "pll") efm_rate_source = TimingRecovery::RateSource::ePll;
        else throw std::runtime_error("--efm-timing must be sync or pll");
    });
    options.option("--symbol-debug-filename", "FILE",
                   "Write one 24-float record per EFM symbol slot to FILE: the table result, the ML "
                   "estimate with its runner-up and scores, and the sliced samples, for scoring the "
                   "symbol decisions against a known stream (ldstack efmscore)", [&] () -> void {
        efm_symbol_debug_filename = *(it++);
    });
    options.option("--subcode-filename", "FILE",
                   "Write the EFM subcode to FILE as text: a line per Q frame with a good CRC (the "
                   "control bits, ADR, track and index, time and absolute time, or the lead-in's TOC "
                   "entry, catalogue number or ISRC; on a laserdisc ADR 4, the chapter) and per R-W "
                   "pack holding graphics (CD+G, LD-G) or CD-TEXT, then the summary: the TOC, the "
                   "tracks seen with their extent, catalogue number, ISRCs and CD-TEXT, which also "
                   "goes to the log at info level", [&] () -> void {
        efm_subcode_filename = *(it++);
    });
    options.option("--graphics-filename", "PREFIX",
                   "Write the CD+G screen the subcode's graphics packs draw (a karaoke CD+G disc, a "
                   "laserdisc's LD-G subtitles) as PREFIX-NNNN-<seconds>.png, 300 x 216 RGBA with the "
                   "alpha from the disc's transparency table, each time it has changed and stood still "
                   "for half a second (or kept changing for five), with the list of files in PREFIX.txt "
                   "and an ffconcat script PREFIX.ffconcat on the audio's timeline for ffmpeg to make a "
                   "movie of them", [&] () -> void {
        efm_graphics_filename = *(it++);
    });
    options.option("--graphics-channels", "LIST",
                   "Draw only the tile blocks of these CD+G channels (0-15, comma separated; all by "
                   "default): a disc's alternative texts, such as the two languages of an LD-G subtitle "
                   "track, each on a channel of its own; the summary counts the tiles per channel", [&] () -> void {
        efm_graphics_channels = 0;
        for (const auto part : std::views::split(std::string_view(*(it++)), ',')) {
            const std::string_view sv(part.begin(), part.end());
            int c;
            if (sv.empty() || std::from_chars(sv.data(), sv.data() + sv.size(), c).ptr != sv.data() + sv.size() || c < 0 || c > 15)
                throw std::runtime_error(std::format("--graphics-channels: '{}' is not a channel 0-15", sv));
            efm_graphics_channels |= (uint16_t)(1 << c);
        }
    });
    options.option("--circ-debug-filename", "FILE",
                   "Write the CIRC decoder's frame-by-frame dump (data and erasure flags around C1 "
                   "and C2) to FILE", [&] () -> void {
        efm_circ_debug_filename = *(it++);
    });
    options.flag("--help", "This text", [&] () -> void {
        usage(std::cout, EXIT_SUCCESS);
    });
    options.flag("--version", "Print the version and exit", [&] () -> void {
        std::cerr << "ac3rf-decode version " << AC3RF_DECODE_VERSION << std::endl;
        did_show_help_or_version = true;
    });

    try {
        bool filename_found = false; // If no filename given, we read from stdin
        while (it != args.cend()) {
            if (const CliOptions::Option *option = options.find(*it)) {
                it++;
                if (option->takesArgument() && it == args.cend())
                    throw std::runtime_error(std::format("{} needs an argument ({})", option->name, option->argument));
                option->action();
            } else if (it->find("!", 0) == 0) {
                it++; // used to ignore options (to easily enable/disable options in debug settings etc.)
            } else if (*it != "-" && it->find("-", 0) == 0) {
                std::cerr << "Unknown option: " << *it << std::endl;
                usage(std::cerr, EXIT_FAILURE);
            } else {
                filename_found = true;
                auto filename = *it;
                InputFormat input_format;
                if (input_format_option.has_value())
                    input_format = input_format_option.value();
                else if (auto detected = inputFormatFromFilename(filename); detected.has_value())
                    input_format = detected.value();
                else
                    throw std::runtime_error("Input format not given and unknown input file suffix");

                if (out_fd == STDOUT_FILENO && isatty(out_fd) && !force_stdout)
                    throw std::runtime_error("Writing output to stdout requires non-terminal stdout, or force using \"-\" output filename");

                StreamLogger log(log_selection, *log_stream, false);
                log.debug(eApplication, std::format("ac3rf-decode version {}", AC3RF_DECODE_VERSION));
                log.info(eApplication, std::format("Processing input file {}", filename));
                processFile(log, operation, initial_seek_seconds, duration_seconds, input_sample_frequency,
                    [&] { auto r = makeInputReader(filename, input_format, block_size, &log);
                          // RF carries no legitimate DC; t-values are small
                          // integers whose mean is the data
                          if (operation != EfmTValues)
                              r->setDcBlocking(true);
                          return r; }(), block_size, out_fd, use_simd,
                    efm_log2_decimation, efm_adaptive_filter_size, efm_retiming_debug_filename,
                    efm_t_values_output_filename, efm_circ_debug_filename, efm_subcode_filename, efm_graphics_filename, efm_graphics_channels, efm_symbol_debug_filename, efm_rate_source, efm_c1_strategy, efm_c1_gate_rank, concealment_debug_filename, efm_test_noise, concealment_impl, target_sample_frequency,
                    analog_cx, analog_output_frequency);

                it++;
            }
        }
        if (!filename_found && !did_show_help_or_version) {
            StreamLogger log(log_selection, *log_stream, false);
            if (!input_format_option.has_value())
                throw std::runtime_error("Input format must be given for stdin");

            log.info(eApplication, std::format("Processing stdin"));
            auto stdin_reader = makeInputReader("-", input_format_option.value(), block_size, &log);
            processFile(log, operation, initial_seek_seconds, duration_seconds, input_sample_frequency,
                std::move(stdin_reader), block_size, out_fd, use_simd,
                efm_log2_decimation, efm_adaptive_filter_size, efm_retiming_debug_filename,
                efm_t_values_output_filename, efm_circ_debug_filename, efm_subcode_filename, efm_graphics_filename, efm_graphics_channels, efm_symbol_debug_filename, efm_rate_source, efm_c1_strategy, efm_c1_gate_rank, concealment_debug_filename, efm_test_noise, concealment_impl, target_sample_frequency,
                analog_cx, analog_output_frequency);
        }
        if (out_fd != 1)
            close(out_fd);
        if (log_stream != &std::cerr)
            delete log_stream;
    } catch (const std::exception &x) {
        StreamLogger log(StreamLogger::c_log_all, std::cerr, false);
        log.error(eApplication, x.what());
        return EXIT_FAILURE;
    }

    return EXIT_SUCCESS;
}
