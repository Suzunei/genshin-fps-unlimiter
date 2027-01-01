#pragma once

enum class Sampling { Native, QHD, UHD };

inline Sampling nextSampling(Sampling value) {
    return value == Sampling::Native ? Sampling::QHD :
           value == Sampling::QHD ? Sampling::UHD : Sampling::Native;
}

inline const char* samplingName(Sampling value) {
    return value == Sampling::Native ? "Native" : value == Sampling::QHD ? "2K" : "4K";
}
