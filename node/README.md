# pulsebroker-client

Connect to [PulseBroker](https://mqtt.pulsecoreengineering.com) from Node.js, with the same calls and messages as the PulseBrokerClient board library. Made by PulseCore Engineering. MIT licence. Needs Node.js 18 or newer.

## Test from your computer

No code and nothing to set up: `npx` downloads the tool the first time. Use a device's username and password from Add device in the portal.

```sh
npx pulsebroker-client send tank1/level 72 --user pb_xxxxxxxxxxxxxxxx --password 'device-password'
npx pulsebroker-client listen 'tank1/#' --user pb_xxxxxxxxxxxxxxxx --password 'device-password'
```

`send` sends one value: a number goes as `{"value":72,"ts":...}`, like a device's reading, and anything else as plain text, such as `send pump1/cmd/pump OFF`. For a device that uses its own field name, `--field level` sends `{"level":72}`, with no JSON to type. `listen` prints every message on the topics until you press Ctrl+C. The password can come from `PULSEBROKER_PASSWORD` instead. `--help` lists the rest.

## In your own code

```sh
npm install pulsebroker-client
```

```js
const { PulseBrokerClient } = require('pulsebroker-client');

const pb = new PulseBrokerClient('pb_xxxxxxxxxxxxxxxx', 'device-password', { name: 'till1' });

pb.reading('sales_total', () => getSalesTotal(), 60000).unit('TZS');   // till1/sales_total every minute
pb.command('display', (text) => showOnScreen(text));                    // till1/cmd/display
pb.on('tank1/level', (level) => console.log('tank 1 is at', level));   // another device in the account

await pb.begin();                           // resolves once online; keeps reconnecting after that
await pb.send('tank1/cmd/pump', 'OFF');     // a full topic, or a name under this device
```

Like the board library, it reconnects with backoff, marks `till1/status` online and offline, keeps readings taken while offline (64 by default), keeps to 5 messages a second unless `maxRate` says more, and publishes `till1/meta` so the portal offers its readings and commands by name. TLS uses Node's own trusted certificates.

Options: `name`, `host`, `port`, `url` (another broker, such as `mqtt://localhost:1883`), `ca`, `keepAlive`, `maxRate`, `bufferSize`, `announce`, `listenOnly` (for a device whose role in the portal is Only listen: it sends nothing, not even `status` or `meta`). Commands or listens that the broker refuses, as it does for an Only send device, are logged.

## Tests

```sh
npm install && npm test     # against a local Aedes broker
```
