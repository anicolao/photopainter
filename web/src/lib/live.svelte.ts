import { project, type Frames } from './projection';
import { signIn, watchEvents, watchRecentTelemetry } from './firebase';
import type { DomainEvent, TelemetryEvent } from './events';

/** Shared live view: all domain events + recent telemetry, and their projection. */
class Live {
	events = $state<DomainEvent[]>([]);
	telemetry = $state<TelemetryEvent[]>([]);
	error = $state<string>('');
	loaded = $state(false);
	now = $state(Date.now());
	frames: Frames = $derived(project(this.events, this.telemetry));
	#started = false;

	start() {
		if (this.#started) return;
		this.#started = true;
		setInterval(() => (this.now = Date.now()), 15_000);
		signIn()
			.then(() => {
				watchEvents((e, err) => {
					if (err) this.error = err.message;
					else { this.events = e; this.loaded = true; }
				});
				watchRecentTelemetry(500, (t, err) => {
					if (err) this.error = err.message;
					else this.telemetry = t;
				});
			})
			.catch((e) => (this.error = `Sign-in failed: ${e.message}`));
	}
}

export const live = new Live();
