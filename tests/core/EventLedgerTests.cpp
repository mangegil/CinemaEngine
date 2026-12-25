#include "Core/EventLedger.h"

bool RunEventLedgerTests()
{
    using namespace Cinema::Core;
    EventLedger ledger;

    const ProviderSignal begin{ ProviderSignalKind::Begin, 2u, 0u, 1u, 10u, 100u };
    const ProviderSignal update{ ProviderSignalKind::Update, 2u, 0u, 2u, 20u, 100u };
    const ProviderSignal end{ ProviderSignalKind::End, 2u, 0u, 3u, 30u, 100u };
    const ProviderSignal lateUpdate{ ProviderSignalKind::Update, 2u, 0u, 4u, 40u, 101u };
    const ProviderSignal nextBegin{ ProviderSignalKind::Begin, 2u, 0u, 5u, 50u, 102u };
    const ProviderSignal nextUpdate{ ProviderSignalKind::Update, 2u, 0u, 6u, 60u, 102u };

    if (ledger.Record(begin).disposition != LedgerDisposition::Observed) return false;
    if (ledger.Record(update).disposition != LedgerDisposition::Observed) return false;
    if (ledger.Record(end).disposition != LedgerDisposition::Tombstoned) return false;
    if (ledger.Record(lateUpdate).disposition != LedgerDisposition::Stale) return false;
    if (ledger.Record(nextBegin).disposition != LedgerDisposition::Observed) return false;
    if (ledger.Record(nextUpdate).disposition != LedgerDisposition::Observed) return false;

    if (ledger.LatestSequence() != 6 || ledger.Size() != 6) return false;
    const auto* latest = ledger.FindLatestProvider(2u, 0u);
    if (!latest || latest->provider.sourceSequence != 6u || latest->disposition != LedgerDisposition::Observed) return false;

    LedgerEntry recent[3]{};
    if (ledger.CopyRecent(recent, 3) != 3) return false;
    if (recent[0].ledgerSequence != 4 || recent[1].ledgerSequence != 5 || recent[2].ledgerSequence != 6) return false;

    CommandEnvelope command{ 99u, { CommandKind::DiagnosticPing, {}, 1u, 2u } };
    const auto& commandEntry = ledger.Record(command);
    if (commandEntry.source != LedgerSource::Command || commandEntry.command.ticket != 99u) return false;
    return ledger.LatestSequence() == 7;
}
