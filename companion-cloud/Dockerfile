FROM python:3.12-slim

ENV PYTHONDONTWRITEBYTECODE=1 \
    PYTHONUNBUFFERED=1

RUN apt-get update \
    && apt-get install -y --no-install-recommends libopus0 libopus-dev \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /app
COPY requirements.txt .
RUN pip install --no-cache-dir -r requirements.txt
COPY companion_cloud ./companion_cloud

RUN mkdir -p /data
VOLUME ["/data"]
EXPOSE 8000
# Render supplies PORT at runtime; local Docker keeps the familiar port 8000.
CMD ["sh", "-c", "exec uvicorn companion_cloud.server:app --host 0.0.0.0 --port ${PORT:-8000}"]
