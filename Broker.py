
import asyncio
from amqtt.broker import Broker



BROKER_CONFIG = {
    "listeners": {
        "default": {
            "type": "tcp",
            "bind": "0.0.0.0:1883"
        }
    },
    "sys_interval": 10,
    "auth": {
        "allow-anonymous": True
    },
    "topic-check": {
        "enabled": True,
        "plugins": ["topic_taboo"]
    }
}


async def main():
    broker = Broker(BROKER_CONFIG)

    await broker.start()

    print("MQTT Broker started!")
    print("Listening on port 1883")

    try:
        await asyncio.Event().wait()
    finally:
        await broker.shutdown()

if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        print("MQTT Broker stopped.")
