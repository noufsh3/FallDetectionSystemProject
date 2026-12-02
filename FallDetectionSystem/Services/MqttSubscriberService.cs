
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

        private int _brokerPort = 1883;
        private string _brokerHost = "127.0.0.1";
        private const string Topic = "#";

        private bool _intentionalDisconnect;

        public event Action<string, string> MessageReceived;

        public bool IsConnected =>
            _mqttClient?.IsConnected == true;

        /// <summary>host:port this dashboard uses (FALL_DETECTION_MQTT_HOST / FALL_DETECTION_MQTT_PORT).</summary>
        public string BrokerAddress => $"{_brokerHost}:{_brokerPort}";

        /// <summary>The client id the broker sees for this dashboard.</summary>
        public string ClientId { get; } = $"WPF-Subscriber-{Guid.NewGuid():N}".Substring(0, 26);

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
                var brokerHost = Environment.GetEnvironmentVariable("FALL_DETECTION_MQTT_HOST");
                if (string.IsNullOrWhiteSpace(brokerHost))
                {
                    brokerHost = "127.0.0.1";
                }
                brokerHost = brokerHost.Trim();
                _brokerHost = brokerHost;
                if (int.TryParse(Environment.GetEnvironmentVariable("FALL_DETECTION_MQTT_PORT"), out var port) &&
                    port is > 0 and < 65536)
                {
                    _brokerPort = port;
                }

                var username = Environment.GetEnvironmentVariable("FALL_DETECTION_MQTT_USERNAME");
                var password = Environment.GetEnvironmentVariable("FALL_DETECTION_MQTT_PASSWORD");
                if (string.IsNullOrWhiteSpace(username) && !string.IsNullOrEmpty(password))
                {
                    Debug.WriteLine("[MQTT CONFIG ERROR] A username is required when a password is set.");
                    return;
                }

                var options = new MqttClientOptionsBuilder()
                    .WithClientId(ClientId)
                    .WithTcpServer(brokerHost, _brokerPort)
                    .WithProtocolVersion(MQTTnet.Formatter.MqttProtocolVersion.V311)
                    .WithCleanSession()
                    .WithKeepAlivePeriod(TimeSpan.FromSeconds(30));

                if (!string.IsNullOrWhiteSpace(username))
                {
                    options.WithCredentials(username, password ?? string.Empty);
                }

                var clientOptions = options.Build();

                Debug.WriteLine(
                    $"[MQTT] Connecting to {brokerHost}:{_brokerPort}"
                );

                await _mqttClient.ConnectAsync(
                    clientOptions, CancellationToken.None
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

        /// <summary>Publishes a command or other message (QoS 1). Returns false when not connected.</summary>
        public async Task<bool> PublishAsync(string topic, string payload)
        {
            if (!IsConnected)
            {
                return false;
            }

            var message = new MqttApplicationMessageBuilder()
                .WithTopic(topic)
                .WithPayload(payload)
                .WithQualityOfServiceLevel(MqttQualityOfServiceLevel.AtLeastOnce)
                .Build();
            try
            {
                await _mqttClient.PublishAsync(message, CancellationToken.None);
                return true;
            }
            catch (Exception ex)
            {
                Debug.WriteLine($"[MQTT PUBLISH ERROR] {ex.Message}");
                return false;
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
