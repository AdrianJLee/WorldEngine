#pragma once

namespace World::Network::Diagnostics
{
    // Game thread only. The active client round owns the totals. No positions,
    // player identities or input payloads are retained for diagnostics.
    void RecordCorrection(float metres);
}
