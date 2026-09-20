// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "HttpFwd.h"
#include "TimerManager.h"
#include "ServerDiscoveryGameInstance.generated.h"

UCLASS()
class WEEK_03_API UServerDiscoveryGameInstance : public UGameInstance
{
	GENERATED_BODY()

public:
	virtual void Init() override;
	virtual void OnStart() override;
	virtual void Shutdown() override;

private:
	enum class EDiscoveryRole : uint8
	{
		None,
		Server,
		Client
	};

	void HandlePostWorldInitialization(UWorld* World, const UWorld::InitializationValues InitializationValues);
	void HandleWorldBeginPlay();

	void RegisterServer();
	void HandleRegisterResponse(FHttpRequestPtr Request, FHttpResponsePtr Response, bool bWasSuccessful);

	void RequestServerInfo();
	void HandleServerInfoResponse(FHttpRequestPtr Request, FHttpResponsePtr Response, bool bWasSuccessful);
	void TryConnectToPendingServer();

	FString GetServerEndpoint() const;

	EDiscoveryRole DiscoveryRole = EDiscoveryRole::None;
	FString DiscoveryBaseUrl = TEXT("http://127.0.0.1:3000");
	int32 GameServerPort = 7777;

	bool bServerRegistrationAttempted = false;
	bool bServerInfoRequestAttempted = false;
	bool bClientTravelStarted = false;

	FString PendingServerAddress;
	int32 ClientTravelRetryCount = 0;
	FTimerHandle ClientTravelRetryTimer;
	FDelegateHandle WorldInitializationHandle;
};
