FROM python:3.13-alpine
WORKDIR /app
COPY flightwall.py fonts.py ./
USER nobody
CMD ["python", "-u", "flightwall.py"]
