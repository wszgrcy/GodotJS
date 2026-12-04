// meta-description: Classic movement for gravity games (platformer, ...)

import gd from "godot";
import jsb from "godot-jsb";

const jump_velocity = -400;

// Get the gravity from the project settings to be synced with RigidBody nodes.
const gravity = gd.ProjectSettings.get_setting("physics/2d/default_gravity") as number;

export default class _CLASS_ extends gd._BASE_ {
    speed = 300;

    _physics_process(delta: number): void {
        let velocity = this.velocity;

        // Add the gravity.
        if (!this.is_on_floor()) {
            velocity.y += gravity * delta;
        }

        // Handle Jump.
        if (gd.Input.is_action_just_pressed("ui_accept") && this.is_on_floor()) {
            velocity.y = jump_velocity;
        }

        // Get the input direction and handle the movement/deceleration.
        // As good practice, you should replace UI actions with custom gameplay actions.
        let direction = gd.Input.get_vector("ui_left", "ui_right", "ui_up", "ui_down");
        if (gd.Vector2.EQUAL(direction, gd.Vector2.ZERO)) {
            velocity.x = direction.x * this.speed;
        } else {
            velocity.x = gd.move_toward(this.velocity.x, 0, this.speed);
        }

        this.velocity = velocity;
        this.move_and_slide();
    }
}

// Registers `speed` as an exported property so that the inspector can edit it.
// Decorators need transpiling, which the engine no longer runs, so this calls the
// low-level registration directly (the same call a decorator would expand to).
jsb.internal.add_script_property(_CLASS_.prototype, {
    name: "speed",
    type: gd.Variant.Type.TYPE_FLOAT,
});
