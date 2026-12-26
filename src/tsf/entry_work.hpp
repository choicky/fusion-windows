#pragma once

#include <cstdint>

namespace fusion::tsf {
// One pending focus observation per thread. A key can consume the work
// before the window wakes. Host-side identity deduplicates across threads.
class EntryWork {
  std::uint64_t generation_ = 1;
  bool due_ = false;
  bool posted_ = false;
public:
  template<class Post> void request(Post post) {
    ++generation_;
    due_ = true;
    if (!posted_)
      posted_ = post();
  }
  void cancel() { ++generation_; due_ = false; }
  bool wake() { posted_ = false; return due_; }
  bool due() const { return due_; }
  std::uint64_t generation() const { return generation_; }
  void consume(std::uint64_t generation) {
    if (generation_ == generation)
      due_ = false;
  }
};
} // namespace fusion::tsf
