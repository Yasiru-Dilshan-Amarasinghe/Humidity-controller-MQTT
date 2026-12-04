"use strict";

(() => {
  const STALE_AFTER_MS = 15000;
  const CONFIRMATION_TIMEOUT_MS = 20000;
  const form = {
    brokerUrl: document.getElementById("brokerUrl"),
    username: document.getElementById("username"),
    password: document.getElementById("password"),
    deviceId: document.getElementById("deviceId"),
    temperatureTarget: document.getElementById("targetTemp"),
    humidityTarget: document.getElementById("targetRh"),
  };
  const ui = {
    brokerStatus: document.getElementById("brokerStatus"),
    deviceStatus: document.getElementById("deviceStatus"),
    freshness: document.getElementById("freshness"),
    sensorLabel: document.getElementById("sensorLabel"),
    temperature: document.getElementById("temperature"),
    humidity: document.getElementById("humidity"),
    sensorError: document.getElementById("sensorError"),
    connectionMessage: document.getElementById("connectionMessage"),
    saveMessage: document.getElementById("saveMessage"),
    connectButton: document.getElementById("connectButton"),
    saveButton: document.getElementById("saveButton"),
  };

  let client = null;
  const connectionInputs = [
    form.brokerUrl, form.username, form.password, form.deviceId,
  ];
  let brokerConnected = false;
  let deviceOnline = null;
  let currentState = null;
  let lastFreshStateAt = 0;
  let pendingConfirmation = null;

  function setBadge(element, label, kind) {
    element.textContent = label;
    element.className = `badge ${kind}`;
  }

  function deviceTopics(deviceId) {
    const root = `humidifier/${deviceId}`;
    return {
      state: `${root}/state`,
      set: `${root}/set`,
      status: `${root}/status`,
    };
  }

  function inputValue(input, minimum, maximum) {
    if (input.value.trim() === "") return null;
    const value = Number(input.value);
    return Number.isFinite(value) && value >= minimum && value <= maximum
      ? value : null;
  }

  function isFresh(now = Date.now()) {
    return currentState !== null && now - lastFreshStateAt <= STALE_AFTER_MS;
  }

  function changedValues() {
    if (!currentState) return null;
    const changes = {};
    const temperature = inputValue(form.temperatureTarget, 0, 50);
    const humidity = inputValue(form.humidityTarget, 0, 100);
    if (temperature === null || humidity === null) return null;
    if (temperature !== currentState.target_temp_c) {
      changes.target_temp_c = temperature;
    }
    if (humidity !== currentState.target_rh) {
      changes.target_rh = humidity;
    }
    return changes;
  }

  function refreshControls(now = Date.now()) {
    const fresh = isFresh(now);
    ui.connectButton.textContent = client ? "Disconnect" : "Connect";
    const changes = changedValues();
    ui.saveButton.disabled = !brokerConnected || deviceOnline !== true || !fresh ||
      pendingConfirmation !== null || !changes || Object.keys(changes).length === 0;

    for (const button of sensorButtons) {
      const selected = currentState?.active_sensor === button.dataset.sensor;
      button.setAttribute("aria-pressed", String(selected));
      button.disabled = selected || !brokerConnected || deviceOnline !== true || !fresh || !!pendingConfirmation;
    }
    if (!currentState) {
      ui.freshness.textContent = "No fresh reading received";
    } else {
      const ageSeconds = Math.max(0, Math.floor((now - lastFreshStateAt) / 1000));
      const receivedAt = new Date(lastFreshStateAt).toLocaleTimeString();
      ui.freshness.textContent = fresh
        ? `Fresh · ${ageSeconds}s ago · ${receivedAt}`
        : `Stale · last received ${ageSeconds}s ago · ${receivedAt}`;
    }
    document.querySelector(".readings").classList.toggle("stale", currentState !== null && !fresh);
  }

  function updateTargets(state) {
    const sameSensor = currentState?.active_sensor === state.active_sensor;
    for (const [input, key] of [
      [form.temperatureTarget, "target_temp_c"],
      [form.humidityTarget, "target_rh"],
    ]) {
      const edited = sameSensor && (input.value.trim() === "" || Number(input.value) !== currentState[key]);
      if (!edited) input.value = String(state[key]);
    }
  }

  function clearState() {
    currentState = null;
    lastFreshStateAt = 0;
    form.temperatureTarget.value = "";
    form.humidityTarget.value = "";
    ui.temperature.innerHTML = "--<small>°C</small>";
    ui.humidity.innerHTML = "--<small>%</small>";
    ui.sensorLabel.textContent = "Sensor: --";
    ui.sensorError.hidden = true;
  }

  function validState(value) {
    return value !== null && typeof value === "object" &&
      typeof value.target_temp_c === "number" && Number.isFinite(value.target_temp_c) &&
      value.target_temp_c >= 0 && value.target_temp_c <= 50 &&
      typeof value.target_rh === "number" && Number.isFinite(value.target_rh) &&
      value.target_rh >= 0 && value.target_rh <= 100 &&
      (value.temp_c === null || (typeof value.temp_c === "number" && Number.isFinite(value.temp_c))) &&
      (value.rh === null || (typeof value.rh === "number" && Number.isFinite(value.rh))) &&
      typeof value.active_sensor === "string";
  }

  function showState(state) {
    updateTargets(state);
    currentState = state;
    ui.connectionMessage.textContent = "Receiving controller state.";
    lastFreshStateAt = Date.now();
    ui.temperature.innerHTML = state.temp_c === null
      ? `--<small>°C</small>` : `${state.temp_c.toFixed(1)}<small>°C</small>`;
    ui.humidity.innerHTML = state.rh === null
      ? `--<small>%</small>` : `${state.rh.toFixed(1)}<small>%</small>`;
    const sensorNames = {
      weather_monitor: "Weather Monitor",
      dht22: "DHT22",
    };
    ui.sensorLabel.textContent = `Sensor: ${sensorNames[state.active_sensor] || state.active_sensor}`;
    ui.sensorError.hidden = state.sensor_error !== true;

    if (pendingConfirmation && lastFreshStateAt >= pendingConfirmation.sentAt) {
      const confirmed = state.active_sensor === pendingConfirmation.sensor && Object.entries(pendingConfirmation.requested)
        .every(([key, target]) => Math.abs(state[key] - target) < 0.05);
      if (confirmed) {
        pendingConfirmation = null;
        ui.saveMessage.textContent = "Controller confirmed the change.";
      }
    }
    refreshControls();
  }

  function handleStatus(payload) {
    const value = payload.toString();
    if (value === "online") {
      deviceOnline = true;
      setBadge(ui.deviceStatus, "Online", "online");
    } else if (value === "offline") {
      deviceOnline = false;
      setBadge(ui.deviceStatus, "Offline", "offline");
    } else {
      return;
    }
    refreshControls();
  }

  function connect() {
    if (client) {
      client.end(true);
      client = null;
      connectionInputs.forEach((input) => { input.disabled = false; });
      brokerConnected = false;
      deviceOnline = null;
      clearState();
      setBadge(ui.brokerStatus, "Not connected", "neutral");
      setBadge(ui.deviceStatus, "Unknown", "neutral");
      ui.connectionMessage.textContent = "Disconnected.";
      ui.saveMessage.textContent = "Connect and wait for a fresh controller state.";
      pendingConfirmation = null;
      refreshControls();
      return;
    }

    let url;
    try {
      url = new URL(form.brokerUrl.value.trim());
    } catch {
      ui.connectionMessage.textContent = "Enter a valid EMQX secure WebSocket URL.";
      return;
    }
    if (url.protocol !== "wss:" || url.port !== "8084" || url.pathname !== "/mqtt" ||
        !form.username.value.trim() || !form.password.value ||
        !/^[A-Za-z0-9_-]{1,24}$/.test(form.deviceId.value)) {
      ui.connectionMessage.textContent =
        "Use wss://<cluster-url>:8084/mqtt, dashboard credentials, and a valid device ID.";
      return;
    }
    if (!window.mqtt || typeof window.mqtt.connect !== "function") {
      ui.connectionMessage.textContent = "MQTT.js did not load. Check the network and reload.";
      return;
    }

    const topics = deviceTopics(form.deviceId.value);
    const sessionId = typeof crypto.randomUUID === "function"
      ? crypto.randomUUID() : `${Date.now()}-${Math.random().toString(16).slice(2)}`;
    ui.connectionMessage.textContent = "Connecting to EMQX Cloud…";
    clearState();
    deviceOnline = null;
    setBadge(ui.deviceStatus, "Unknown", "neutral");
    setBadge(ui.brokerStatus, "Connecting", "neutral");
    connectionInputs.forEach((input) => { input.disabled = true; });
    try {
      const mqttClient = window.mqtt.connect(url.toString(), {
        clientId: `humidifier-dashboard-${sessionId}`,
        username: form.username.value.trim(),
        password: form.password.value,
        clean: true,
        connectTimeout: 10000,
        keepalive: 30,
        reconnectPeriod: 3000,
        protocolVersion: 4,
      });
      client = mqttClient;

      mqttClient.on("connect", () => {
        brokerConnected = true;
        setBadge(ui.brokerStatus, "Broker connected", "online");
        ui.connectionMessage.textContent = "Connected. Waiting for the ESP32 state.";
        mqttClient.subscribe([topics.state, topics.status], { qos: 1 }, (error, granted) => {
          if (error || granted?.some(entry => entry.qos === 128)) {
            ui.connectionMessage.textContent = "Topic subscription failed.";
          }
        });
        refreshControls();
      });
      mqttClient.on("message", (topic, payload, packet) => {
        if (topic === topics.status) {
          handleStatus(payload);
        } else if (topic === topics.state) {
          if (packet.retain) {
            ui.connectionMessage.textContent = "Ignoring retained state; waiting for a live reading.";
            return;
          }
          try {
            const value = JSON.parse(payload.toString());
            if (!validState(value)) throw new Error("Invalid state");
            showState(value);
          } catch {
            ui.connectionMessage.textContent = "Received an invalid controller state message.";
          }
        }
      });
      mqttClient.on("error", () => {
        ui.connectionMessage.textContent = "Broker connection error. Check the URL and credentials.";
      });
      mqttClient.on("offline", () => {
        brokerConnected = false;
        setBadge(ui.brokerStatus, "Broker offline", "offline");
        refreshControls();
      });
      mqttClient.on("close", () => {
        if (client !== mqttClient) return;
        brokerConnected = false;
        setBadge(ui.brokerStatus, "Broker disconnected", "offline");
        refreshControls();
      });
    } catch {
      client = null;
      connectionInputs.forEach((input) => { input.disabled = false; });
      setBadge(ui.brokerStatus, "Not connected", "neutral");
      ui.connectionMessage.textContent = "Could not start the MQTT browser connection.";
      refreshControls();
    }
  }

  function save() {
    if (!client || !brokerConnected || deviceOnline !== true || !isFresh()) return;
    const changes = changedValues();
    if (!changes || Object.keys(changes).length === 0) return;

    publishChange({ ...changes, target_sensor: currentState.active_sensor }, currentState.active_sensor, changes);
  }

  function publishChange(payload, sensor, changes) {
    if (!client || !brokerConnected || deviceOnline !== true || !isFresh() || pendingConfirmation) return;
    const request = {
      sensor,
      requested: changes,
      sentAt: Date.now(),
    };
    pendingConfirmation = request;
    ui.saveMessage.textContent = "Waiting for controller to report the change…";
    refreshControls();
    client.publish(deviceTopics(form.deviceId.value).set, JSON.stringify(payload),
      { qos: 1, retain: false }, (error) => {
        if (error) {
          if (pendingConfirmation !== request) return;
          pendingConfirmation = null;
          ui.saveMessage.textContent = "Publish failed; the controller was not confirmed.";
          refreshControls();
          return;
        }
        if (pendingConfirmation === request) {
          ui.saveMessage.textContent =
            "Waiting for controller. The broker accepted the message; this is not confirmation.";
        }
      });
  }

  const sensorButtons = document.querySelectorAll("[data-sensor]");
  for (const button of sensorButtons) {
    button.addEventListener("click", () => {
      const sensor = button.dataset.sensor;
      publishChange({ active_sensor: sensor }, sensor, {});
    });
  }
  document.getElementById("returnSettings").addEventListener("click", () => {
    const menu = document.getElementById("sensorMenu");
    menu.open = false;
    menu.querySelector("summary").focus();
  });

  ui.connectButton.addEventListener("click", connect);
  ui.saveButton.addEventListener("click", save);
  for (const input of [form.temperatureTarget, form.humidityTarget]) {
    input.addEventListener("input", () => refreshControls());
  }

  window.setInterval(() => {
    const now = Date.now();
    if (pendingConfirmation && now - pendingConfirmation.sentAt > CONFIRMATION_TIMEOUT_MS) {
      pendingConfirmation = null;
      ui.saveMessage.textContent =
        "Timed out: no fresh controller state confirmed the requested change.";
    }
    refreshControls(now);
  }, 1000);
})();
