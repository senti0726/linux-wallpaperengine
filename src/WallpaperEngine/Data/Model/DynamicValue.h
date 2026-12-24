#pragma once

#include "Color.h"
#include "Types.h"

#include <functional>
#include <glm/glm.hpp>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace WallpaperEngine::Data::Model {
class DynamicValue;

struct ConditionInfo {
    std::string name;
    std::string condition;
};

struct ScriptContext {
    struct Object {
	int id;
	std::string name;
    } object;
};

/**
 * A WE timeline animation on a property ("animation": {"c0": [...keys], "c1": ..., "options": {...}}):
 * one key list per component, frames at options.fps, looped over options.length frames
 */
struct TimelineKey {
    float frame = 0.0f;
    float value = 0.0f;
    bool backEnabled = false;
    bool frontEnabled = false;
    glm::vec2 back = { -1.0f, 0.0f };
    glm::vec2 front = { 1.0f, 0.0f };
};

/** a named point on an animation: scripts of its layer get it in animationEvent (event, value) */
struct AnimationEvent {
    float frame = 0.0f;
    std::string name;
};

struct TimelineAnimation {
    std::vector<std::vector<TimelineKey>> channels; // c0, c1, ... (sorted by frame)
    float fps = 30.0f;
    float length = 0.0f; // frames
    enum Mode { Loop, Mirror, Single } mode = Loop;
    bool wrapLoop = false;
    /** "relative": true tracks are offsets from the value the scene set (3233141951's head:
     * origin keys 0 -> -25, scale keys from 0); the rest are absolute (every alpha seen so far).
     * base = the value when the animation was attached */
    bool relative = false;
    glm::vec4 base = {};
    /** "name": what scripts' getAnimation (name) looks up */
    std::string name;
    /** "parent" and "children": timelines linked in the editor, by property name. Scripts control the owner and
     * its children follow */
    std::string parent;
    std::vector<std::string> children;
    /** sorted by frame, the file's order where two share one. Of linked timelines only the owner's fire */
    std::vector<AnimationEvent> events;

    /** its own clock, as WE 2.9.23: position (seconds) + time since `since` * rate while it plays. "startpaused"
     * and stop () hold it at 0, an ended "single" one at its end; a held timeline still drives its value */
    double position = 0.0;
    double since = 0.0;
    double rate = 1.0;
    bool paused = false;
    bool ended = false;
    /** the position whose events have fired: the last tick's, or where a script moved the clock since */
    double ticked = 0.0;

    [[nodiscard]] double getPosition () const;
    /** the frame shown: the position folded into [0, length] by the mode */
    [[nodiscard]] float getFrame () const;
    [[nodiscard]] bool isPlaying () const { return !this->paused && !this->ended; }
    /** continues, or starts over when it had ended */
    void play ();
    void pause ();
    void stop ();
    void setFrame (float frame);
    void setRate (double newRate);

    /** value of channel `c` at `frame` (already folded into [0, length] by the caller) */
    [[nodiscard]] float sample (size_t c, float frame) const;
};

/**
 * The events an animation's clock passes on its way from frame `from` to frame `to` (both unwrapped), in the order it
 * meets them. WE 2.9.23's rule: the frame it leaves counts and the one it reaches doesn't, unless a "single" ends there
 */
[[nodiscard]] std::vector<AnimationEvent> crossedEvents (
    const std::vector<AnimationEvent>& events, double from, double to, double length, TimelineAnimation::Mode mode, bool ended
);

/** what DynamicValue::tickAnimations () reports to: the script engines */
class AnimationListener {
public:
    virtual ~AnimationListener () = default;
    /** a new frame starts, before any timeline moves */
    virtual void animationsTicking () = 0;
    /** the timeline on `value` passed an event; its new value is already set */
    virtual void animationEvent (const DynamicValue& value, const AnimationEvent& event) = 0;
};

/**
 * Class that represents different types of dynamic values
 */
class DynamicValue {
public:
    enum UnderlyingType {
	Null = 0,
	Vec4 = 4,
	Vec3 = 5,
	Vec2 = 6,
	Float = 7,
	Int = 8,
	Boolean = 9,
	String = 10,
    };

    enum UpdateSource {
	Initialization = 0,
	Script = 1,
	User = 2,
    };

    DynamicValue () = default;
    DynamicValue (const DynamicValue& other);
    explicit DynamicValue (const glm::vec4& value);
    explicit DynamicValue (const glm::vec3& value);
    explicit DynamicValue (const glm::vec2& value);
    explicit DynamicValue (float value);
    explicit DynamicValue (int value);
    explicit DynamicValue (bool value);
    explicit DynamicValue (const std::string& value);
    explicit DynamicValue (const Model::Color& value);
    virtual ~DynamicValue ();

    [[nodiscard]] const glm::vec4& getVec4 () const;
    [[nodiscard]] const glm::vec3& getVec3 () const;
    [[nodiscard]] const glm::vec2& getVec2 () const;
    [[nodiscard]] const float& getFloat () const;
    [[nodiscard]] const int& getInt () const;
    [[nodiscard]] const bool& getBool () const;
    [[nodiscard]] const std::string& getString () const;
    [[nodiscard]] UnderlyingType getType () const;
    [[nodiscard]] virtual std::string toString () const;

    virtual void update (float newValue, UpdateSource source);
    virtual void update (int newValue, UpdateSource source);
    virtual void update (bool newValue, UpdateSource source);
    virtual void update (const glm::vec2& newValue, UpdateSource source);
    virtual void update (const glm::vec3& newValue, UpdateSource source);
    virtual void update (const glm::vec4& newValue, UpdateSource source);
    virtual void update (const std::string& newValue, UpdateSource source);
    virtual void update (const Model::Color& newValue, UpdateSource source);
    virtual void update (const DynamicValue& other, UpdateSource source);
    /**
     * Sets the current value to null
     */
    virtual void update (UpdateSource source);

    /**
     * Registers the given callback to be called when the value changes
     *
     * @param callback
     *
     * @return The de-register function to call when the listener is no longer needed
     */
    std::function<void ()> listen (const std::function<void (const DynamicValue&, UpdateSource)>& callback);
    /**
     * Connects the current instance to the given instance, updating this instance's value
     * based on the given instance's value
     *
     * @param other
     *
     * @return The de-register function to call when the listener is no longer needed
     */
    void connect (DynamicValue* other);

    /**
     * Connects this value to the user property it is bound to, and remembers what the scene stores for it
     *
     * @param anyType a script's own property, which takes whatever the user property holds
     */
    void bindProperty (DynamicValue& property, bool anyType = false);
    /** how many values are bound to a property right now: the `from` of useStored () for the ones bound later */
    [[nodiscard]] static std::size_t boundCount ();
    /**
     * Sets every value bound to one of these properties to what the scene stores for it, skipping the first `from`
     */
    static void useStored (const Properties& properties, std::size_t from = 0);
    /**
     * Sets every value bound to one of these properties to the property's value
     */
    static void useProperties (const Properties& properties);

    /**
     * Disconnects the current instance from all the connections to stop notifying
     * new value changes
     */
    void disconnect ();

    /**
     * Associates a condition with the dynamic value to apply proper checks
     *
     * @param condition
     */
    void attachCondition (const ConditionInfo& condition);
    /**
     * Associates a script source with the dynamic value to allow for dynamic updates
     *
     * @param source The script code to associate to this value
     */
    void setScriptSource (const std::string& source);
    /**
     * Clears the associated script to this dynamic value
     */
    void clearScriptSource ();
    /**
     * @return The current script source associated with this dynamic value
     */
    [[nodiscard]] const std::optional<std::string>& getScriptSource () const;
    /**
     * @return The script properties associated with this dynamic value (if any)
     */
    [[nodiscard]] std::map<std::string, UserSettingUniquePtr>& getProperties ();
    /**
     * Updates the script properties associated with this dynamic value
     */
    void setProperties (std::map<std::string, UserSettingUniquePtr> properties);
    /**
     * Drives this value from a timeline animation: tickAnimations() sets it every frame
     */
    void setAnimation (const TimelineAnimation& animation);
    [[nodiscard]] const std::optional<TimelineAnimation>& getAnimation () const;
    /** the same one for scripts to control, or nullptr; safe to call with a value that is already gone */
    [[nodiscard]] static TimelineAnimation* findAnimation (const DynamicValue* value);
    /**
     * Evaluates every animated value at the given scene time (seconds)
     */
    static void tickAnimations (double time);
    static void addAnimationListener (AnimationListener& listener);
    static void removeAnimationListener (AnimationListener& listener);

private:
    /**
     * Notifies any listeners that the value has changed
     */
    void propagate (UpdateSource source) const;
    /**
     * Applies WE's type rules to a value coming from the bound property
     *
     * @return Whether the value still has to be copied as it is
     */
    bool updateFromProperty (const DynamicValue& property, UpdateSource source);

    std::shared_ptr<bool> m_aliveFlag = std::make_shared<bool> (true);
    std::list<std::function<void (const DynamicValue&, UpdateSource)>> m_listeners = {};
    std::vector<std::function<void ()>> m_connections = {};
    std::optional<std::string> m_scriptSource = std::nullopt;
    std::optional<TimelineAnimation> m_animation = std::nullopt;

    glm::vec4 m_vec4 = {};
    glm::vec3 m_vec3 = {};
    glm::vec2 m_vec2 = {};
    float m_float = 0.0f;
    int m_int = 0;
    bool m_bool = false;
    std::string m_string;
    UnderlyingType m_type = Null;
    std::optional<ConditionInfo> m_condition = std::nullopt;
    /** the user property this value follows, and the "value" scene.json has beside it */
    const DynamicValue* m_property = nullptr;
    std::unique_ptr<DynamicValue> m_stored = nullptr;
    bool m_takesAnyType = false;
    /** All the properties this script takes in */
    std::map<std::string, UserSettingUniquePtr> m_properties;
};
}
