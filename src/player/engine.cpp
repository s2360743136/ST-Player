#include "player/engine.h"

#include "ffmpeg/av.h"

namespace mp {

void initialize_engine(bool verbose) { av::install_log_callback(verbose); }

}  // namespace mp
