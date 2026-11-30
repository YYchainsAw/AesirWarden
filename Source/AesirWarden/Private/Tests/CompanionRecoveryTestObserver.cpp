#include "Tests/CompanionRecoveryTestObserver.h"

#include "Services/Companion/CompanionRecoverySubsystem.h"

void UAesirCompanionRecoveryTestObserver::HandleStatus()
{
	if (bHandled || !Recovery.IsValid()) { return; }
	bHandled = true;
	++HandledCount;
	if (bAcknowledge) { Recovery->ConfirmExecution(Binding, Origin, Receipt); }
	else { Recovery->SuspendSession(); }
}
