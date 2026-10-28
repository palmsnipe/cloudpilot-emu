import assert from 'assert';

import { PenInput } from '../helper/PenInput';

describe('pen input', () => {
    it('sends the first contact and flushes the latest throttled position before release', () => {
        let time = 1;
        const events: Array<Array<number> | 'up'> = [];
        const input = new PenInput(
            (x, y) => events.push([x, y]),
            () => events.push('up'),
            () => time,
        );
        input.move(10, 20);
        time += 5;
        input.move(40, 50);
        time += 5;
        input.move(70, 80);
        input.release();
        assert.deepEqual(events, [[10, 20], [70, 80], 'up']);

        input.move(90, 100);
        input.release();
        assert.deepEqual(events.slice(-2), [[90, 100], 'up']);
    });

    it('keeps intermediate positions when the throttle interval has elapsed', () => {
        let time = 0;
        const events: Array<Array<number> | 'up'> = [];
        const input = new PenInput(
            (x, y) => events.push([x, y]),
            () => events.push('up'),
            () => time,
        );
        input.move(1, 2);
        time = 25;
        input.move(3, 4);
        input.release();
        assert.deepEqual(events, [[1, 2], [3, 4], 'up']);
    });
});
