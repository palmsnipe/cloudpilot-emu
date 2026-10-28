/** Coalesce rapid pen moves while preserving the first and final positions. */
export class PenInput {
    constructor(
        private sendDown: (x: number, y: number) => void,
        private sendUp: () => void,
        private now: () => number = () => performance.now(),
    ) {}

    move(x: number, y: number): void {
        const timestamp = this.now();
        const firstContact = !this.down;
        this.down = true;
        if (!firstContact && timestamp - this.lastUpdate < 25) {
            this.pending = [x, y];
            return;
        }

        this.pending = undefined;
        this.sendDown(x, y);
        this.lastUpdate = timestamp;
    }

    release(): void {
        if (this.down) {
            if (this.pending) this.sendDown(...this.pending);
            this.sendUp();
        }
        this.lastUpdate = 0;
        this.down = false;
        this.pending = undefined;
    }

    private lastUpdate = 0;
    private down = false;
    private pending: [number, number] | undefined;
}
