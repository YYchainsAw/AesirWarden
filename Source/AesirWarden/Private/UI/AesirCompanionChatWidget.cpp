#include "UI/AesirCompanionChatWidget.h"

#include "AesirWarden.h"

#include "Blueprint/WidgetTree.h"
#include "Components/Border.h"
#include "Components/Button.h"
#include "Components/CanvasPanel.h"
#include "Components/CanvasPanelSlot.h"
#include "Components/HorizontalBox.h"
#include "Components/HorizontalBoxSlot.h"
#include "Components/ScrollBox.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "Components/VerticalBoxSlot.h"
#include "Framework/AesirCombatPrototypePlayerController.h"
#include "Input/Reply.h"
#include "InputCoreTypes.h"
#include "Services/Companion/CompanionChatSubsystem.h"
#include "Services/Companion/CompanionRecoverySubsystem.h"

void UAesirCompanionChatWidget::NativeOnInitialized()
{
	Super::NativeOnInitialized();
	SetIsFocusable(true);
	if (WidgetTree && !WidgetTree->RootWidget)
	{
		BuildFallbackPanel();
	}
	if (ChatInput)
	{
		ChatInput->OnTextCommitted.AddUniqueDynamic(this, &UAesirCompanionChatWidget::HandleTextCommitted);
	}
}

void UAesirCompanionChatWidget::BuildFallbackPanel()
{
	UCanvasPanel* Canvas = WidgetTree->ConstructWidget<UCanvasPanel>(UCanvasPanel::StaticClass(), TEXT("ChatCanvas"));
	WidgetTree->RootWidget = Canvas;
	UBorder* Panel = WidgetTree->ConstructWidget<UBorder>();
	Panel->SetBrushColor(FLinearColor(0.025f, 0.035f, 0.045f, 0.97f));
	Panel->SetPadding(FMargin(20.0f));
	UCanvasPanelSlot* PanelSlot = Canvas->AddChildToCanvas(Panel);
	PanelSlot->SetAnchors(FAnchors(0.5f));
	PanelSlot->SetAlignment(FVector2D(0.5f));
	PanelSlot->SetSize(FVector2D(640.0f, 460.0f));

	UVerticalBox* Content = WidgetTree->ConstructWidget<UVerticalBox>();
	Panel->SetContent(Content);
	UHorizontalBox* Header = WidgetTree->ConstructWidget<UHorizontalBox>();
	Content->AddChildToVerticalBox(Header);
	CompanionName = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("CompanionName"));
	Header->AddChildToHorizontalBox(CompanionName)->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
	UButton* Close = WidgetTree->ConstructWidget<UButton>();
	UTextBlock* CloseLabel = WidgetTree->ConstructWidget<UTextBlock>();
	CloseLabel->SetText(NSLOCTEXT("CompanionChat", "Close", "关闭 (Esc)"));
	Close->SetContent(CloseLabel);
	Close->OnClicked.AddUniqueDynamic(this, &UAesirCompanionChatWidget::RequestClose);
	Header->AddChildToHorizontalBox(Close);
	RecoveryStatus = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("RecoveryStatus"));
	RecoveryStatus->SetAutoWrapText(true);
	RecoveryStatus->SetVisibility(ESlateVisibility::Collapsed);
	Content->AddChildToVerticalBox(RecoveryStatus);

	TranscriptScroll = WidgetTree->ConstructWidget<UScrollBox>(UScrollBox::StaticClass(), TEXT("TranscriptScroll"));
	UVerticalBoxSlot* ScrollSlot = Content->AddChildToVerticalBox(TranscriptScroll);
	ScrollSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
	ScrollSlot->SetPadding(FMargin(0.0f, 12.0f));
	Transcript = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("Transcript"));
	Transcript->SetAutoWrapText(true);
	TranscriptScroll->AddChild(Transcript);

	UHorizontalBox* Composer = WidgetTree->ConstructWidget<UHorizontalBox>();
	Content->AddChildToVerticalBox(Composer);
	ChatInput = WidgetTree->ConstructWidget<UEditableTextBox>(UEditableTextBox::StaticClass(), TEXT("ChatInput"));
	ChatInput->SetHintText(NSLOCTEXT("CompanionChat", "Hint", "聊天，或输入“艾莉 跟随我”“艾莉 原地等我”…"));
	ChatInput->SetClearKeyboardFocusOnCommit(false);
	Composer->AddChildToHorizontalBox(ChatInput)->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
	UButton* Send = WidgetTree->ConstructWidget<UButton>();
	UTextBlock* SendLabel = WidgetTree->ConstructWidget<UTextBlock>();
	SendLabel->SetText(NSLOCTEXT("CompanionChat", "Send", "发送"));
	Send->SetContent(SendLabel);
	Send->OnClicked.AddUniqueDynamic(this, &UAesirCompanionChatWidget::SendMessage);
	Composer->AddChildToHorizontalBox(Send)->SetPadding(FMargin(8.0f, 0.0f, 0.0f, 0.0f));

	UHorizontalBox* Recovery = WidgetTree->ConstructWidget<UHorizontalBox>();
	Content->AddChildToVerticalBox(Recovery)->SetPadding(FMargin(0.0f, 8.0f, 0.0f, 0.0f));
	UButton* Retry = WidgetTree->ConstructWidget<UButton>();
	UTextBlock* RetryLabel = WidgetTree->ConstructWidget<UTextBlock>();
	RetryLabel->SetText(NSLOCTEXT("CompanionChat", "Retry", "重试上一条"));
	Retry->SetContent(RetryLabel);
	Retry->OnClicked.AddUniqueDynamic(this, &UAesirCompanionChatWidget::RetryMessage);
	Recovery->AddChildToHorizontalBox(Retry);
	UButton* Cancel = WidgetTree->ConstructWidget<UButton>();
	UTextBlock* CancelLabel = WidgetTree->ConstructWidget<UTextBlock>();
	CancelLabel->SetText(NSLOCTEXT("CompanionChat", "Cancel", "取消请求"));
	Cancel->SetContent(CancelLabel);
	Cancel->OnClicked.AddUniqueDynamic(this, &UAesirCompanionChatWidget::CancelMessage);
	Recovery->AddChildToHorizontalBox(Cancel)->SetPadding(FMargin(8.0f, 0.0f, 0.0f, 0.0f));
	SynchronizationRetry = WidgetTree->ConstructWidget<UButton>(UButton::StaticClass(), TEXT("SynchronizationRetry"));
	UTextBlock* SynchronizationLabel = WidgetTree->ConstructWidget<UTextBlock>();
	SynchronizationLabel->SetText(NSLOCTEXT("CompanionChat", "RetrySynchronization", "重试同步"));
	SynchronizationRetry->SetContent(SynchronizationLabel);
	SynchronizationRetry->OnClicked.AddUniqueDynamic(this, &UAesirCompanionChatWidget::RetrySynchronization);
	SynchronizationRetry->SetVisibility(ESlateVisibility::Collapsed);
	Recovery->AddChildToHorizontalBox(SynchronizationRetry)->SetPadding(FMargin(8.0f, 0.0f, 0.0f, 0.0f));
}

void UAesirCompanionChatWidget::ActivateChat()
{
	DeactivateChat();
	if (UGameInstance* Instance = GetGameInstance())
	{
		BoundChat = Instance->GetSubsystem<UCompanionChatSubsystem>();
		BoundRecovery = Instance->GetSubsystem<UCompanionRecoverySubsystem>();
	}
	if (UCompanionChatSubsystem* Chat = BoundChat.Get())
	{
		Chat->OnReplyReceived.AddUniqueDynamic(this, &UAesirCompanionChatWidget::HandleReply);
		Chat->OnRequestFailed.AddUniqueDynamic(this, &UAesirCompanionChatWidget::HandleFailure);
		Chat->OnConversationReset.AddUniqueDynamic(this, &UAesirCompanionChatWidget::ResetConversation);
		Chat->OnCombatHandoffStarted.AddUniqueDynamic(this, &UAesirCompanionChatWidget::HandleCombatHandoff);
	}
	ResetConversation();
	if (UCompanionRecoverySubsystem* Recovery = BoundRecovery.Get())
	{
		Recovery->OnStatusChanged.AddUniqueDynamic(this, &UAesirCompanionChatWidget::UpdateRecoveryStatus);
	}
	UpdateRecoveryStatus();
	FocusChatInput();
}

void UAesirCompanionChatWidget::DeactivateChat()
{
	if (UCompanionRecoverySubsystem* Recovery = BoundRecovery.Get())
	{
		Recovery->OnStatusChanged.RemoveDynamic(this, &UAesirCompanionChatWidget::UpdateRecoveryStatus);
	}
	BoundRecovery.Reset();
	if (UCompanionChatSubsystem* Chat = BoundChat.Get())
	{
		Chat->OnReplyReceived.RemoveDynamic(this, &UAesirCompanionChatWidget::HandleReply);
		Chat->OnRequestFailed.RemoveDynamic(this, &UAesirCompanionChatWidget::HandleFailure);
		Chat->OnConversationReset.RemoveDynamic(this, &UAesirCompanionChatWidget::ResetConversation);
		Chat->OnCombatHandoffStarted.RemoveDynamic(this, &UAesirCompanionChatWidget::HandleCombatHandoff);
	}
	BoundChat.Reset();
}

void UAesirCompanionChatWidget::UpdateRecoveryStatus()
{
	if (!RecoveryStatus) { return; }
	const UCompanionRecoverySubsystem* Recovery = BoundRecovery.Get();
	const FString Status = Recovery ? Recovery->GetStatusMessage() : FString();
	RecoveryStatus->SetText(FText::FromString(Status));
	RecoveryStatus->SetVisibility(Status.IsEmpty() ? ESlateVisibility::Collapsed : ESlateVisibility::HitTestInvisible);
	if (SynchronizationRetry) { SynchronizationRetry->SetVisibility(Status.IsEmpty() ? ESlateVisibility::Collapsed : ESlateVisibility::Visible); }
}

void UAesirCompanionChatWidget::RetrySynchronization()
{
	if (UCompanionRecoverySubsystem* Recovery = BoundRecovery.Get()) { Recovery->RetrySynchronization(); }
}

void UAesirCompanionChatWidget::FocusChatInput()
{
	if (ChatInput)
	{
		ChatInput->SetUserFocus(GetOwningPlayer());
		ChatInput->SetKeyboardFocus();
	}
	else
	{
		SetKeyboardFocus();
	}
}

void UAesirCompanionChatWidget::ResetConversation()
{
	TranscriptLines.Reset();
	if (Transcript)
	{
		Transcript->SetText(FText::GetEmpty());
	}
	if (ChatInput)
	{
		ChatInput->SetText(FText::GetEmpty());
	}
	if (CompanionName)
	{
		const UCompanionChatSubsystem* Chat = BoundChat.Get();
		CompanionName->SetText(FText::FromString(Chat ? Chat->GetSelectedCompanionId() : FString()));
	}
}

void UAesirCompanionChatWidget::AppendLine(const FString& Speaker, const FString& Message)
{
	if (Message.IsEmpty())
	{
		return;
	}
	TranscriptLines.Add(Speaker + TEXT(": ") + Message);
	if (TranscriptLines.Num() > 100)
	{
		TranscriptLines.RemoveAt(0, TranscriptLines.Num() - 100);
	}
	if (Transcript)
	{
		Transcript->SetText(FText::FromString(FString::Join(TranscriptLines, TEXT("\n\n"))));
	}
	if (TranscriptScroll)
	{
		TranscriptScroll->ScrollToEnd();
	}
}

void UAesirCompanionChatWidget::SendMessage()
{
	if (!ChatInput)
	{
		UE_LOG(LogAesirWarden, Display, TEXT("Companion chat submit rejected: origin=button reason=INPUT_UNAVAILABLE"));
		return;
	}
	SubmitMessage(ChatInput->GetText().ToString(), TEXT("button"));
}

void UAesirCompanionChatWidget::SubmitMessage(const FString& SubmittedText, const TCHAR* Source)
{
	UCompanionChatSubsystem* Chat = BoundChat.Get();
	const FString Text = SubmittedText.TrimStartAndEnd();
	UE_LOG(LogAesirWarden, Display, TEXT("Companion chat submit: origin=%s chars=%d visible=%d combat=%d"),
		Source, Text.Len(), IsVisible(), Chat && Chat->IsCombatHandoffActive());
	if (bSubmittingMessage || !ChatInput || !Chat || !IsVisible())
	{
		UE_LOG(LogAesirWarden, Display, TEXT("Companion chat submit rejected: origin=%s reason=%s"), Source,
			bSubmittingMessage ? TEXT("SUBMIT_IN_PROGRESS") : (!ChatInput ? TEXT("INPUT_UNAVAILABLE") : (!Chat ? TEXT("SESSION_UNAVAILABLE") : TEXT("PANEL_HIDDEN"))));
		return;
	}
	if (Text.IsEmpty())
	{
		UE_LOG(LogAesirWarden, Display, TEXT("Companion chat submit rejected: origin=%s reason=EMPTY_TEXT"), Source);
		return;
	}
	if (Text.Len() > 500)
	{
		UE_LOG(LogAesirWarden, Display, TEXT("Companion chat submit rejected: origin=%s reason=TEXT_TOO_LONG"), Source);
		HandleFailure(TEXT("消息不能超过 500 个字符。"));
		return;
	}
	TGuardValue<bool> SendingGuard(bSubmittingMessage, true);
	const FText DraftBeforeDispatch = ChatInput->GetText();
	const int32 LinesBeforeDispatch = TranscriptLines.Num();
	const bool bAccepted = Chat->SendChatMessage(Text);
	UE_LOG(LogAesirWarden, Display, TEXT("Companion chat submit result: origin=%s accepted=%d chars=%d"), Source, bAccepted, Text.Len());
	if (bAccepted)
	{
		AppendLine(TEXT("你"), Text);
		// Rejecting locally must not erase a message which never entered a queue.
		// A synchronous callback may also have supplied a different draft.
		if (DraftBeforeDispatch.EqualTo(ChatInput->GetText())) { ChatInput->SetText(FText::GetEmpty()); }
	}
	else if (IsVisible() && BoundChat.Get() == Chat && TranscriptLines.Num() == LinesBeforeDispatch)
	{
		AppendLine(TEXT("提示"), TEXT("消息暂未发送，输入已保留，请稍后重试。"));
	}
	if (IsVisible() && BoundChat.Get() == Chat) { FocusChatInput(); }
}

void UAesirCompanionChatWidget::HandleTextCommitted(const FText& Text, ETextCommit::Type CommitMethod)
{
	if (CommitMethod == ETextCommit::OnEnter)
	{
		SubmitMessage(Text.ToString(), TEXT("enter"));
	}
}

void UAesirCompanionChatWidget::HandleCombatHandoff()
{
	UE_LOG(LogAesirWarden, Display, TEXT("Companion chat draft preserved: reason=combat_handoff chars=%d"),
		ChatInput ? ChatInput->GetText().ToString().Len() : 0);
	AppendLine(TEXT("提示"), TEXT("正在进入战斗，未发送的内容已保留。"));
}

void UAesirCompanionChatWidget::RetryMessage()
{
	if (UCompanionChatSubsystem* Chat = BoundChat.Get())
	{
		if (!Chat->RetryLastMessage())
		{
			HandleFailure(TEXT("没有可重试的请求，或原请求预算已过期；可取消请求后重新发送。"));
		}
	}
	FocusChatInput();
}

void UAesirCompanionChatWidget::CancelMessage()
{
	if (UCompanionChatSubsystem* Chat = BoundChat.Get())
	{
		Chat->ResetConversation();
		AppendLine(TEXT("提示"), TEXT("已清除本地等待；旧回包将被忽略，可发送新消息。"));
	}
	FocusChatInput();
}

void UAesirCompanionChatWidget::HandleReply(const FCompanionChatReply& Reply)
{
	const UCompanionChatSubsystem* Chat = BoundChat.Get();
	if (Chat && IsVisible() && Reply.CompanionId == Chat->GetSelectedCompanionId())
	{
		AppendLine(Reply.CompanionId, Reply.ReplyText);
	}
}

void UAesirCompanionChatWidget::HandleFailure(const FString& Error)
{
	if (BoundChat.IsValid() && IsVisible())
	{
		AppendLine(TEXT("提示"), Error);
	}
}

void UAesirCompanionChatWidget::RequestClose()
{
	if (AAesirCombatPrototypePlayerController* Controller = Cast<AAesirCombatPrototypePlayerController>(GetOwningPlayer()))
	{
		Controller->CloseCompanionChat();
	}
}

FReply UAesirCompanionChatWidget::NativeOnPreviewKeyDown(const FGeometry& Geometry, const FKeyEvent& Event)
{
	if (Event.GetKey() == EKeys::Escape)
	{
		RequestClose();
		return FReply::Handled();
	}
	return Super::NativeOnPreviewKeyDown(Geometry, Event);
}

void UAesirCompanionChatWidget::NativeDestruct()
{
	DeactivateChat();
	Super::NativeDestruct();
}
