// Copyright Epic Games, Inc. All Rights Reserved.

#include "ServerDiscoveryGameInstance.h"

#include "Dom/JsonObject.h"
#include "GameFramework/PlayerController.h"
#include "HttpModule.h"
#include "Interfaces/IHttpRequest.h"
#include "Interfaces/IHttpResponse.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

DEFINE_LOG_CATEGORY_STATIC(LogServerDiscovery, Log, All);

namespace ServerDiscovery
{
	constexpr int32 MaxClientTravelRetries = 40;
	constexpr float ClientTravelRetryIntervalSeconds = 0.25f;
}

void UServerDiscoveryGameInstance::Init()
{
	Super::Init();

	FString RoleValue;
	if (FParse::Value(FCommandLine::Get(), TEXT("DiscoveryRole="), RoleValue))
	{
		if (RoleValue.Equals(TEXT("Server"), ESearchCase::IgnoreCase))
		{
			DiscoveryRole = EDiscoveryRole::Server;
			UE_LOG(LogServerDiscovery, Log, TEXT("[Discovery] Role: Server"));
		}
		else if (RoleValue.Equals(TEXT("Client"), ESearchCase::IgnoreCase))
		{
			DiscoveryRole = EDiscoveryRole::Client;
			UE_LOG(LogServerDiscovery, Log, TEXT("[Discovery] Role: Client"));
		}
		else
		{
			UE_LOG(LogServerDiscovery, Warning, TEXT("[Discovery] Unknown role '%s'. Discovery is disabled."), *RoleValue);
		}
	}

	FString UrlOverride;
	if (FParse::Value(FCommandLine::Get(), TEXT("DiscoveryUrl="), UrlOverride) && !UrlOverride.IsEmpty())
	{
		DiscoveryBaseUrl = MoveTemp(UrlOverride);
	}

	while (DiscoveryBaseUrl.EndsWith(TEXT("/")))
	{
		DiscoveryBaseUrl.LeftChopInline(1);
	}

	int32 PortOverride = 0;
	if (FParse::Value(FCommandLine::Get(), TEXT("port="), PortOverride) && PortOverride > 0 && PortOverride <= 65535)
	{
		GameServerPort = PortOverride;
	}

	if (DiscoveryRole == EDiscoveryRole::Server)
	{
		WorldInitializationHandle = FWorldDelegates::OnPostWorldInitialization.AddUObject(
			this,
			&UServerDiscoveryGameInstance::HandlePostWorldInitialization);
	}
}

void UServerDiscoveryGameInstance::OnStart()
{
	Super::OnStart();

	if (DiscoveryRole == EDiscoveryRole::Server)
	{
		if (UWorld* World = GetWorld(); World && World->HasBegunPlay())
		{
			HandleWorldBeginPlay();
		}
	}
	else if (DiscoveryRole == EDiscoveryRole::Client)
	{
		RequestServerInfo();
	}
}

void UServerDiscoveryGameInstance::Shutdown()
{
	if (WorldInitializationHandle.IsValid())
	{
		FWorldDelegates::OnPostWorldInitialization.Remove(WorldInitializationHandle);
		WorldInitializationHandle.Reset();
	}

	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearTimer(ClientTravelRetryTimer);
	}

	Super::Shutdown();
}

void UServerDiscoveryGameInstance::HandlePostWorldInitialization(
	UWorld* World,
	const UWorld::InitializationValues InitializationValues)
{
	if (DiscoveryRole != EDiscoveryRole::Server || !World || World->GetGameInstance() != this)
	{
		return;
	}

	World->OnWorldBeginPlay.AddUObject(this, &UServerDiscoveryGameInstance::HandleWorldBeginPlay);
}

void UServerDiscoveryGameInstance::HandleWorldBeginPlay()
{
	if (DiscoveryRole != EDiscoveryRole::Server || bServerRegistrationAttempted)
	{
		return;
	}

	UWorld* World = GetWorld();
	if (!World)
	{
		UE_LOG(LogServerDiscovery, Error, TEXT("[Discovery] Cannot register server: World is not available."));
		return;
	}

	if (World->GetNetMode() != NM_ListenServer)
	{
		UE_LOG(LogServerDiscovery, Warning,
			TEXT("[Discovery] Server role was requested, but the World is not a Listen Server yet (NetMode=%d)."),
			static_cast<int32>(World->GetNetMode()));
		return;
	}

	UE_LOG(LogServerDiscovery, Log, TEXT("[Discovery] Listen Server Started"));
	RegisterServer();
}

void UServerDiscoveryGameInstance::RegisterServer()
{
	if (bServerRegistrationAttempted)
	{
		return;
	}

	bServerRegistrationAttempted = true;
	UE_LOG(LogServerDiscovery, Log, TEXT("[Discovery] Registering Server..."));

	TSharedRef<FJsonObject> JsonObject = MakeShared<FJsonObject>();
	JsonObject->SetNumberField(TEXT("port"), GameServerPort);

	FString RequestBody;
	TSharedRef<TJsonWriter<>> JsonWriter = TJsonWriterFactory<>::Create(&RequestBody);
	if (!FJsonSerializer::Serialize(JsonObject, JsonWriter))
	{
		UE_LOG(LogServerDiscovery, Error, TEXT("[Discovery] Server registration failed: could not serialize JSON."));
		return;
	}

	FHttpRequestRef Request = FHttpModule::Get().CreateRequest();
	Request->SetURL(GetServerEndpoint());
	Request->SetVerb(TEXT("POST"));
	Request->SetHeader(TEXT("Content-Type"), TEXT("application/json"));
	Request->SetContentAsString(RequestBody);
	Request->OnProcessRequestComplete().BindUObject(this, &UServerDiscoveryGameInstance::HandleRegisterResponse);

	if (!Request->ProcessRequest())
	{
		UE_LOG(LogServerDiscovery, Error,
			TEXT("[Discovery] Server registration failed: HTTP request could not be started. URL=%s"),
			*GetServerEndpoint());
	}
}

void UServerDiscoveryGameInstance::HandleRegisterResponse(
	FHttpRequestPtr Request,
	FHttpResponsePtr Response,
	bool bWasSuccessful)
{
	const int32 StatusCode = Response.IsValid() ? Response->GetResponseCode() : 0;
	const TCHAR* FailureReason = Request.IsValid() ? LexToString(Request->GetFailureReason()) : TEXT("Unknown");

	if (!bWasSuccessful || !Response.IsValid())
	{
		UE_LOG(LogServerDiscovery, Error,
			TEXT("[Discovery] Server registration failed: HTTP status=%d, reason=%s"),
			StatusCode,
			FailureReason);
		return;
	}

	if (StatusCode < 200 || StatusCode >= 300)
	{
		UE_LOG(LogServerDiscovery, Error,
			TEXT("[Discovery] Server registration failed: HTTP status=%d, response=%s"),
			StatusCode,
			*Response->GetContentAsString());
		return;
	}

	UE_LOG(LogServerDiscovery, Log, TEXT("[Discovery] Server Registered Successfully"));
}

void UServerDiscoveryGameInstance::RequestServerInfo()
{
	if (bServerInfoRequestAttempted)
	{
		return;
	}

	bServerInfoRequestAttempted = true;
	UE_LOG(LogServerDiscovery, Log, TEXT("[Discovery] Requesting Server Info..."));

	FHttpRequestRef Request = FHttpModule::Get().CreateRequest();
	Request->SetURL(GetServerEndpoint());
	Request->SetVerb(TEXT("GET"));
	Request->SetHeader(TEXT("Accept"), TEXT("application/json"));
	Request->OnProcessRequestComplete().BindUObject(this, &UServerDiscoveryGameInstance::HandleServerInfoResponse);

	if (!Request->ProcessRequest())
	{
		UE_LOG(LogServerDiscovery, Error,
			TEXT("[Discovery] Server info request failed: HTTP request could not be started. URL=%s"),
			*GetServerEndpoint());
	}
}

void UServerDiscoveryGameInstance::HandleServerInfoResponse(
	FHttpRequestPtr Request,
	FHttpResponsePtr Response,
	bool bWasSuccessful)
{
	const int32 StatusCode = Response.IsValid() ? Response->GetResponseCode() : 0;
	const TCHAR* FailureReason = Request.IsValid() ? LexToString(Request->GetFailureReason()) : TEXT("Unknown");

	if (!bWasSuccessful || !Response.IsValid())
	{
		UE_LOG(LogServerDiscovery, Error,
			TEXT("[Discovery] Server info request failed: HTTP status=%d, reason=%s"),
			StatusCode,
			FailureReason);
		return;
	}

	if (StatusCode < 200 || StatusCode >= 300)
	{
		UE_LOG(LogServerDiscovery, Error,
			TEXT("[Discovery] Server info request failed: HTTP status=%d, response=%s"),
			StatusCode,
			*Response->GetContentAsString());
		return;
	}

	TSharedPtr<FJsonObject> JsonObject;
	const TSharedRef<TJsonReader<>> JsonReader = TJsonReaderFactory<>::Create(Response->GetContentAsString());
	if (!FJsonSerializer::Deserialize(JsonReader, JsonObject) || !JsonObject.IsValid())
	{
		UE_LOG(LogServerDiscovery, Error,
			TEXT("[Discovery] Server info request failed: invalid JSON. HTTP status=%d, response=%s"),
			StatusCode,
			*Response->GetContentAsString());
		return;
	}

	FString ServerIp;
	double ServerPortValue = 0.0;
	if (!JsonObject->TryGetStringField(TEXT("ip"), ServerIp)
		|| !JsonObject->TryGetNumberField(TEXT("port"), ServerPortValue))
	{
		UE_LOG(LogServerDiscovery, Error,
			TEXT("[Discovery] Server info request failed: JSON must contain 'ip' and 'port'. HTTP status=%d"),
			StatusCode);
		return;
	}

	const int32 ServerPort = static_cast<int32>(ServerPortValue);
	if (ServerIp.IsEmpty()
		|| ServerPortValue != static_cast<double>(ServerPort)
		|| ServerPort <= 0
		|| ServerPort > 65535)
	{
		UE_LOG(LogServerDiscovery, Error,
			TEXT("[Discovery] Server info request failed: invalid address values ip='%s', port=%g."),
			*ServerIp,
			ServerPortValue);
		return;
	}

	PendingServerAddress = ServerIp.Contains(TEXT(":"))
		? FString::Printf(TEXT("[%s]:%d"), *ServerIp, ServerPort)
		: FString::Printf(TEXT("%s:%d"), *ServerIp, ServerPort);

	UE_LOG(LogServerDiscovery, Log, TEXT("[Discovery] Server Found: %s"), *PendingServerAddress);
	TryConnectToPendingServer();
}

void UServerDiscoveryGameInstance::TryConnectToPendingServer()
{
	if (bClientTravelStarted || PendingServerAddress.IsEmpty())
	{
		return;
	}

	if (APlayerController* PlayerController = GetFirstLocalPlayerController())
	{
		if (UWorld* World = GetWorld())
		{
			World->GetTimerManager().ClearTimer(ClientTravelRetryTimer);
		}

		bClientTravelStarted = true;
		UE_LOG(LogServerDiscovery, Log, TEXT("[Discovery] Connecting to Server..."));
		PlayerController->ClientTravel(PendingServerAddress, TRAVEL_Absolute);
		return;
	}

	++ClientTravelRetryCount;
	if (ClientTravelRetryCount >= ServerDiscovery::MaxClientTravelRetries)
	{
		UE_LOG(LogServerDiscovery, Error,
			TEXT("[Discovery] Connection failed: local PlayerController was not created within %.1f seconds."),
			ServerDiscovery::MaxClientTravelRetries * ServerDiscovery::ClientTravelRetryIntervalSeconds);
		return;
	}

	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().SetTimer(
			ClientTravelRetryTimer,
			this,
			&UServerDiscoveryGameInstance::TryConnectToPendingServer,
			ServerDiscovery::ClientTravelRetryIntervalSeconds,
			false);
	}
	else
	{
		UE_LOG(LogServerDiscovery, Error,
			TEXT("[Discovery] Connection failed: World is not available while waiting for PlayerController."));
	}
}

FString UServerDiscoveryGameInstance::GetServerEndpoint() const
{
	return DiscoveryBaseUrl + TEXT("/server");
}
