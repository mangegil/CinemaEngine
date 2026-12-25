#pragma once

#include "RE/Skyrim.h"
#include "REL/Relocation.h"

#include <cstdint>

namespace OCinema::OStimAPI
{
    using f32 = float;

    // Public OStim Thread API V1 ABI prefix. Method order is intentionally
    // identical to the proven OCamera integration source and must not change.
    enum class InterfaceVersion : std::uint8_t
    {
        V1
    };

    enum class APIResult : std::uint8_t
    {
        OK,
        Invalid,
        Failed
    };

    enum class ThreadEvent : std::uint8_t
    {
        ThreadStarted,
        ThreadEnded,
        NodeChanged,
        ControlInput
    };

    enum class Controls : std::uint8_t
    {
        Up,
        Down,
        Left,
        Right,
        Toggle,
        Yes,
        No,
        Menu,
        KEY_HIDE,
        AlignMenu,
        SearchMenu
    };

    struct KeyData final
    {
        std::int32_t keyUp;
        std::int32_t keyDown;
        std::int32_t keyLeft;
        std::int32_t keyRight;
        std::int32_t keyYes;
        std::int32_t keyEnd;
        std::int32_t keyToggle;
        std::int32_t keySearch;
        std::int32_t keyAlignment;
        std::int32_t keySceneStart;
        std::int32_t keyNpcSceneStart;
        std::int32_t keySpeedUp;
        std::int32_t keySpeedDown;
        std::int32_t keyPullOut;
        std::int32_t keyAutoMode;
        std::int32_t keyFreeCam;
        std::int32_t keyHideUI;
    };

    struct ActorData final
    {
        std::uint32_t formID;
        f32 excitement;
        bool isFemale;
        bool hasSchlong;
        std::int32_t timesClimaxed;
    };

    struct NavigationData final
    {
        const char* sceneId;
        const char* destinationId;
        const char* icon;
        const char* description;
        const char* border;
        bool isTransition;
    };

    using ThreadEventCallback = void (*)(ThreadEvent, std::uint32_t, void*);
    using ControlEventCallback = void (*)(Controls, std::uint32_t, void*);

    class IThreadInterface
    {
    public:
        virtual std::uint32_t GetPlayerThreadID() noexcept = 0;
        virtual bool IsThreadValid(std::uint32_t threadID) noexcept = 0;
        virtual const char* GetCurrentSceneID(std::uint32_t threadID) noexcept = 0;
        virtual std::uint32_t GetActorCount(std::uint32_t threadID) noexcept = 0;
        virtual std::uint32_t GetActors(std::uint32_t threadID, ActorData* buffer, std::uint32_t bufferSize) noexcept = 0;
        virtual std::uint32_t GetNavigationCount(std::uint32_t threadID) noexcept = 0;
        virtual std::uint32_t GetNavigationOptions(std::uint32_t threadID, NavigationData* buffer, std::uint32_t bufferSize) noexcept = 0;
        virtual APIResult NavigateToScene(std::uint32_t threadID, const char* sceneID) noexcept = 0;
        virtual bool IsTransition(std::uint32_t threadID) noexcept = 0;
        virtual bool IsInSequence(std::uint32_t threadID) noexcept = 0;
        virtual bool IsAutoMode(std::uint32_t threadID) noexcept = 0;
        virtual bool IsPlayerControlDisabled(std::uint32_t threadID) noexcept = 0;
        virtual void RegisterEventCallback(ThreadEventCallback callback, void* userData) noexcept = 0;
        virtual void UnregisterEventCallback(ThreadEventCallback callback) noexcept = 0;
        virtual void RegisterControlCallback(ControlEventCallback callback, void* userData) noexcept = 0;
        virtual void UnregisterControlCallback(ControlEventCallback callback) noexcept = 0;
        virtual void SetExternalUIEnabled(bool enabled) noexcept = 0;
        virtual void GetKeyData(KeyData* outData) noexcept = 0;
    };

    using RequestThreadAPI = IThreadInterface* (*)(InterfaceVersion, const char*, REL::Version);

    namespace Scene
    {
        enum class InterfaceVersion : std::uint8_t
        {
            V1
        };

        enum class APIResult : std::uint8_t
        {
            OK,
            Invalid,
            Failed
        };

        class ISceneInterface
        {
        public:
            virtual APIResult StartScene(
                const char* pluginName,
                RE::TESObjectREFR* furniture,
                const char* startingAnimation,
                RE::Actor* actors[256],
                std::uint32_t* threadID) noexcept = 0;
            virtual APIResult StartCoupleScene(
                const char* pluginName,
                RE::TESObjectREFR* furniture,
                const char* startingAnimation,
                RE::Actor* dominant,
                RE::Actor* submissive,
                std::uint32_t* threadID) noexcept = 0;
            virtual APIResult StartThreesomeScene(
                const char* pluginName,
                RE::TESObjectREFR* furniture,
                const char* startingAnimation,
                RE::Actor* firstActor,
                RE::Actor* secondActor,
                RE::Actor* thirdActor,
                std::uint32_t* threadID) noexcept = 0;
            virtual APIResult StartFoursomeScene(
                const char* pluginName,
                RE::TESObjectREFR* furniture,
                const char* startingAnimation,
                RE::Actor* firstActor,
                RE::Actor* secondActor,
                RE::Actor* thirdActor,
                RE::Actor* fourthActor,
                std::uint32_t* threadID) noexcept = 0;
            virtual APIResult StopScene(const char* pluginName, std::uint32_t threadID) noexcept = 0;
            virtual APIResult SetAutoMode(const char* pluginName, std::uint32_t threadID, bool autoMode) noexcept = 0;
            virtual APIResult TryGetAutoMode(const char* pluginName, std::uint32_t threadID, bool* autoMode) noexcept = 0;
        };

        using RequestSceneAPI = ISceneInterface* (*)(InterfaceVersion, const char*, REL::Version);
    }
}
