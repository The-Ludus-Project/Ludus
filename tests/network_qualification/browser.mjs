import createPlayer from "./ludus_network_browser.mjs";

const control = 0;
const input = 1;
const bulk = 3;
const ok = 0;
const wouldBlock = 2;
const headerBytes = 24;
const delay = () => new Promise(resolve => setTimeout(resolve, 0));

export async function connect({url, fingerprint, ticket, mismatch, frameLimit}) {
    const player = await createPlayer();
    const cooked = new Uint8Array(await (await fetch("./fixture.bin")).arrayBuffer());
    if (cooked.length !== 8 || ticket.length !== 24) throw new Error("Invalid cooked fixture or ticket");
    player.HEAPU8.set(cooked, player._GetCookedBytes());
    player.HEAPU8.set(ticket, player._GetTicketBytes());

    const session = new WebTransport(url, {
        requireUnreliable: true,
        serverCertificateHashes: [{algorithm: "sha-256", value: new Uint8Array(fingerprint)}],
    });
    const writers = new Map();
    let failure = null;
    let stopped = false;
    const fail = error => {
        if (!stopped) failure = String(error);
    };

    async function push(lane, bytes, isReliable) {
        if (bytes.length < headerBytes || bytes.length > frameLimit) throw new Error("Invalid LNET frame size");
        while (!stopped) {
            player.HEAPU8.set(bytes, player._GetIngress());
            const result = player._PushFrame(lane, bytes.length);
            if (result === ok || (!isReliable && result === wouldBlock)) return;
            if (result !== wouldBlock) throw new Error("LNET receive rejected");
            await delay();
        }
    }

    async function readStream(lane, readable) {
        const reader = readable.getReader();
        // Each frame has a two-byte big-endian length, independent of QUIC chunk boundaries.
        const pending = new Uint8Array(frameLimit + 2);
        let count = 0;
        let end = 2;
        while (!stopped) {
            const {value, done} = await reader.read();
            if (done) {
                if (count !== 0) throw new Error("Truncated reliable LNET frame");
                return;
            }
            let offset = 0;
            while (offset < value.length) {
                const copied = Math.min(end - count, value.length - offset);
                pending.set(value.subarray(offset, offset + copied), count);
                count += copied;
                offset += copied;
                if (count === 2 && end === 2) {
                    const size = new DataView(pending.buffer).getUint16(0);
                    if (size < headerBytes || size > frameLimit) throw new Error("Invalid reliable LNET length");
                    end = size + 2;
                }
                if (count === end) {
                    await push(lane, pending.subarray(2, end), true);
                    count = 0;
                    end = 2;
                }
            }
        }
    }

    async function readDatagrams() {
        const reader = session.datagrams.readable.getReader();
        while (!stopped) {
            const {value, done} = await reader.read();
            if (done) return;
            const lane = value[0];
            if (lane !== input && lane !== 2) throw new Error("Unexpected datagram lane");
            await push(lane, value.subarray(1), false);
        }
    }

    try {
        await session.ready;
        if (session.datagrams.maxDatagramSize < frameLimit + 1) {
            throw new Error(`WebTransport offers ${session.datagrams.maxDatagramSize} datagram bytes. The fixture needs ${frameLimit + 1}; use a browser with that capacity.`);
        }
        for (const lane of [control, bulk]) {
            const stream = await session.createBidirectionalStream();
            const writer = stream.writable.getWriter();
            await writer.write(Uint8Array.of(lane));
            writers.set(lane, writer);
            readStream(lane, stream.readable).catch(fail);
        }
        const datagrams = session.datagrams.writable.getWriter();
        readDatagrams().catch(fail);

        if (!player._StartPlayer(Number(mismatch))) throw new Error("Could not start the LNET client");
        async function pump() {
            let size;
            while (!stopped) {
                if (failure !== null) return;
                player._PumpPlayer();
                while ((size = player._PopFrame()) !== 0) {
                    const lane = player._GetOutboundLane();
                    const pointer = player._GetOutboundBytes();
                    const bytes = player.HEAPU8.subarray(pointer, pointer + size);
                    if (writers.has(lane)) {
                        const payload = new Uint8Array(size + 2);
                        new DataView(payload.buffer).setUint16(0, size);
                        payload.set(bytes, 2);
                        await writers.get(lane).write(payload);
                    } else {
                        const payload = new Uint8Array(size + 1);
                        payload[0] = lane;
                        payload.set(bytes, 1);
                        await datagrams.write(payload);
                    }
                }
                await delay();
            }
        }
        pump().catch(fail);
        session.closed.then(() => { stopped = true; }, fail);
    } catch (error) {
        session.close();
        throw error;
    }

    return {
        submit: choice => player._SubmitChoice(choice),
        state: () => [0, 1, 2].map(field => player._ReadReplica(field)),
        failure: () => failure,
        close: () => {
            stopped = true;
            player._ClosePlayer();
            session.close();
        },
    };
}
