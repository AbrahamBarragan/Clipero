#pragma once
#include <deque>
#include <memory>
#include "Frame.h"

class BufferCircular {
public:
    BufferCircular(size_t capacidad) : capacidad_(capacidad) {}

    void Agregar(std::unique_ptr<Frame> frame) {
        if (frames_.size() >= capacidad_) {
            frames_.pop_front();
        }
        frames_.push_back(std::move(frame));
    }

private:
    size_t capacidad_;
    std::deque<std::unique_ptr<Frame>> frames_;
};