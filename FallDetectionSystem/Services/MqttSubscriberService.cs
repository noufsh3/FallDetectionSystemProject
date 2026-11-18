
using MQTTnet;
using MQTTnet.Protocol;
using System;
using System.Buffers;
using System.Diagnostics;
using System.Text;
using System.Threading;
using System.Threading.Tasks;

namespace FallDetectionSystem.Services
{
    public class MqttSubscriberService
    {
        private IMqttClient _mqttClient;
        private readonly MqttClientFactory _factory;

        private CancellationTokenSource _reconnectCts;
        private Task _reconnectTask;

        private const string BrokerIP = "192.168.8.251";
        private const int BrokerPort = 1883;
        private const string Topic = "#";

        private bool _intentionalDisconnect;

        public event Action<string, string> MessageReceived;

        public bool IsConnected =>
            _mqttClient?.IsConnected == true;

        public MqttSubscriberService()
        {
            _factory = new MqttClientFactory();
            _mqttClient = _factory.CreateMqttClient();

            _mqttClient.ApplicationMessageReceivedAsync += e =>
            {
                string topic = e.ApplicationMessage.Topic;

                string payload = Encoding.UTF8.GetString(
                    e.ApplicationMessage.Payload.ToArray()
                );

                Debug.WriteLine(
                    $"[MQTT RECEIVED] Topic: {topic}"
                );

                Debug.WriteLine(
                    $"[MQTT RECEIVED] Payload: {payload}"
                );

                MessageReceived?.Invoke(topic, payload);

                return Task.CompletedTask;
            };

            _mqttClient.ConnectedAsync += e =>
            {
                Debug.WriteLine("[MQTT] Connected to broker!");

                return Task.CompletedTask;
            };

            _mqttClient.DisconnectedAsync += e =>
            {
                Debug.WriteLine("[MQTT] Disconnected!");
                Debug.WriteLine($"Reason: {e.Reason}");
                Debug.WriteLine($"Exception: {e.Exception?.Message}");

                if (!_intentionalDisconnect)
                {
                    StartReconnect();
                }

                return Task.CompletedTask;
            };
        }

        public async Task ConnectAsync()
        {
            try
            {
                var options = new MqttClientOptionsBuilder()
                    .WithClientId($"WPF-Subscriber-{Guid.NewGuid()}")
                    .WithTcpServer("192.168.8.250", 1883)
                    .WithProtocolVersion(MQTTnet.Formatter.MqttProtocolVersion.V311)
                    .WithCleanSession()
                    .WithKeepAlivePeriod(TimeSpan.FromSeconds(30))
                    .Build();

                Debug.WriteLine(
                    $"[MQTT] Connecting to {BrokerIP}:{BrokerPort}"
                );

                await _mqttClient.ConnectAsync(
                    options, CancellationToken.None
                );

                Debug.WriteLine(
                    $"[MQTT] IsConnected: {IsConnected}"
                );

                if (IsConnected)
                {
                    await SubscribeAsync(Topic);
                }
            }
            catch (Exception ex)
            {
                Debug.WriteLine(
                    $"[MQTT CONNECTION ERROR] {ex}"
                );

                StartReconnect();
            }
        }

        public async Task SubscribeAsync(string topic)
        {
            if (!IsConnected)
            {
                Debug.WriteLine(
                    "[MQTT] Cannot subscribe: Not connected."
                );

                return;
            }

            var subscribeOptions =
                new MqttClientSubscribeOptionsBuilder()
                    .WithTopicFilter(f => f
                        .WithTopic(topic)
                        .WithQualityOfServiceLevel(
                            MqttQualityOfServiceLevel.AtLeastOnce
                        ))
                    .Build();

            var result = await _mqttClient.SubscribeAsync(
                subscribeOptions,
                CancellationToken.None
            );

            foreach (var item in result.Items)
            {
                Debug.WriteLine(
                    $"[MQTT] Subscription: {item.TopicFilter.Topic}"
                );

                Debug.WriteLine(
                    $"[MQTT] Result: {item.ResultCode}"
                );
            }
        }

        private void StartReconnect()
        {
            if (_intentionalDisconnect ||
                _reconnectTask != null &&
                !_reconnectTask.IsCompleted)
            {
                return;
            }

            _reconnectCts = new CancellationTokenSource();

            _reconnectTask = ReconnectLoopAsync(
                _reconnectCts.Token
            );
        }

        private async Task ReconnectLoopAsync(
            CancellationToken cancellationToken)
        {
            int delaySeconds = 3;

            while (!cancellationToken.IsCancellationRequested)
            {
                try
                {
                    if (IsConnected)
                        return;

                    Debug.WriteLine(
                        $"[MQTT] Reconnecting in {delaySeconds} seconds..."
                    );

                    await Task.Delay(
                        TimeSpan.FromSeconds(delaySeconds),
                        cancellationToken
                    );

                    await ConnectAsync();

                    if (IsConnected)
                    {
                        Debug.WriteLine(
                            "[MQTT] Reconnected successfully!"
                        );

                        return;
                    }

                    delaySeconds = Math.Min(
                        delaySeconds * 2, 30
                    );
                }
                catch (OperationCanceledException)
                {
                    return;
                }
                catch (Exception ex)
                {
                    Debug.WriteLine(
                        $"[MQTT RECONNECT ERROR] {ex.Message}"
                    );
                }
            }
        }

        public async Task DisconnectAsync()
        {
            _intentionalDisconnect = true;

            _reconnectCts?.Cancel();

            if (_reconnectTask != null)
            {
                try
                {
                    await _reconnectTask;
                }
                catch (OperationCanceledException)
                {
                    // Expected during shutdown.
                }
            }

            if (IsConnected)
            {
                await _mqttClient.DisconnectAsync();
            }

            Debug.WriteLine("[MQTT] Application disconnected.");
        }
    }
}
