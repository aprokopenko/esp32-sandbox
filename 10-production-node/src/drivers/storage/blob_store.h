#pragma once
#include <stdint.h>
#include <stddef.h>

namespace drivers {

enum class BlobOpRc : uint8_t {
  Ok,
  NotFound,  // no such namespace or key: first start, or after erase
  TooBig,    // the stored blob is larger than the buffer (out len = stored size)
  Error,     // storage error (the implementation logs the details)
};

// Blob get/set per namespace. Knows nothing about what is inside the blob.
// Contract for every implementation:
//   - one setBlob() is atomic: after a power loss there is the old blob or the new one, never a mix;
//   - calls from different tasks are safe; the caller keeps its own data consistent.
// Init (flash, files, ...) is not part of the interface: the owner of the implementation does it.
class BlobStore {
public:
  virtual ~BlobStore() = default;

  // len: in = buffer size, out = bytes read (or the stored size on TooBig).
  virtual BlobOpRc getBlob(const char *ns, const char *key, void *buf, size_t &len) = 0;
  virtual BlobOpRc setBlob(const char *ns, const char *key, const void *buf, size_t len) = 0;
  // NotFound is not an error here: the key is gone in both cases.
  virtual BlobOpRc erase(const char *ns, const char *key) = 0;
};

}  // namespace drivers
