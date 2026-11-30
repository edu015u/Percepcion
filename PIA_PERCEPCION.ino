#include <Wire.h>
#include <Adafruit_VL53L0X.h>
#include <Arduino_RouterBridge.h>
#include <Arduino_LED_Matrix.h>
#include <Servo.h>

// Laberinto + camara + entrega de kits. Arduino UNO Q.
enum Movimiento { PARADO, ADELANTE, IZQUIERDA, DERECHA };
struct Paso { Movimiento movimiento; unsigned long duracion; };
void aplicarMovimiento(Movimiento movimiento);
void iniciarSecuencia(const Paso* pasos, int cantidad);
void iniciarAtencion(int estado);
void mostrarDibujo(int dibujo);
void detener();
bool validarRojoCerca();

const int trig = 7, echo = 8;
Adafruit_VL53L0X sensorIzquierda;
bool vlDisponible = false;
// La distancia usa la misma correccion de -1.5 cm que el monitor "left".
const float DISTANCIA_MAX_ROJO = 17.0;

const int RPWM_IZQ = 3, LPWM_IZQ = 5;
const int RPWM_DER = 6, LPWM_DER = 9;
int velocidad = 120;

Servo servoMotor;
const int PIN_SERVO = 11;
const int ANGULO_REPOSO = 45, ANGULO_LIBERAR = 180;
const unsigned long TIEMPO_LIBERAR = 1500, TIEMPO_REGRESAR = 1500;
const unsigned long TIEMPO_ILESO = 3000;
// Exigir ausencia sostenida despues de atender, no solo un cuadro rechazado.
const unsigned long TIEMPO_REARME = 2000;
const unsigned long MAX_INTERVALO_MENSAJES = 1500;
bool victimaBloqueada = false;
bool contandoAusencia = false;
unsigned long inicioAusencia = 0;
// 0: libre, 1: espera ileso, 2: cremallera atras, 3: regreso.
int faseAtencion = 0;
int kitsPendientes = 0;
int victimaEnAtencion = 0;
unsigned long inicioFase = 0, inicioPausa = 0;

Arduino_LED_Matrix matriz;
const unsigned long tiempoSinOrden = 5000;
unsigned long ultimaOrden = 0;
int estadoActual = 0;
bool recibiendoOrdenes = false;
const char dibujos[5][7][6] = {
 {"00000","00000","00000","11111","00000","00000","00000"},
 {"10001","10001","10001","10001","10001","01010","00100"},
 {"10001","11001","11001","10101","10011","10011","10001"},
 {"11110","10001","10001","11110","10100","10010","10001"},
 {"10001","10001","01010","00100","01010","10001","10001"}
};
uint8_t imagen[104] = {0};
const Paso maniobraDerecha[] = {{PARADO,150},{DERECHA,2850},{PARADO,1500}};
const Paso maniobraIzquierda[] = {
 {PARADO,150},{ADELANTE,2000},{IZQUIERDA,2700},{PARADO,1000},{ADELANTE,2000}
};
const Paso esperaLectura[] = {{PARADO,500}};
const Paso* secuenciaActual = nullptr;
int cantidadPasos = 0, pasoActual = 0;
unsigned long inicioPaso = 0;

void controlarMotor(int pinR, int pinL, int vel) {
 vel = constrain(vel, -255, 255);
 analogWrite(pinR, 0); analogWrite(pinL, 0);
 if (vel > 0) analogWrite(pinR, vel);
 else if (vel < 0) analogWrite(pinL, -vel);
}
void avanzar(int vel) {
 controlarMotor(RPWM_IZQ,LPWM_IZQ,vel); controlarMotor(RPWM_DER,LPWM_DER,vel);
}
void retroceder(int vel) {
 controlarMotor(RPWM_IZQ,LPWM_IZQ,-vel); controlarMotor(RPWM_DER,LPWM_DER,-vel);
}
void girarIzquierda(int vel) {
 controlarMotor(RPWM_IZQ,LPWM_IZQ,-vel); controlarMotor(RPWM_DER,LPWM_DER,vel);
}
void girarDerecha(int vel) {
 controlarMotor(RPWM_IZQ,LPWM_IZQ,vel); controlarMotor(RPWM_DER,LPWM_DER,-vel);
}
void detener() {
 controlarMotor(RPWM_IZQ,LPWM_IZQ,0); controlarMotor(RPWM_DER,LPWM_DER,0);
}
void mostrarDibujo(int dibujo) {
 for (int i=0; i<104; i++) imagen[i]=0;
 for (int fila=0; fila<7; fila++)
  for (int columna=0; columna<5; columna++)
   imagen[fila*13+columna+4] = dibujos[dibujo][fila][columna]=='1' ? 1 : 0;
 matriz.draw(imagen);
}

// Medir al recibir rojo: no reutilizar la ultima distancia del laberinto.
// provide_safe ejecuta esta funcion en el mismo hilo que loop().
bool validarRojoCerca() {
 if (!vlDisponible) {
  Monitor.println("ROJO RECHAZADO: sensor izquierdo no disponible");
  return false;
 }
 VL53L0X_RangingMeasurementData_t medida = {};
 if (sensorIzquierda.rangingTest(&medida, false) != VL53L0X_ERROR_NONE || medida.RangeStatus != 0) {
  Monitor.println("ROJO RECHAZADO: lectura izquierda invalida");
  return false;
 }
 float izquierdaCm = medida.RangeMilliMeter / 10.0 - 1.5;
 bool cerca = izquierdaCm > 0.0 && izquierdaCm < DISTANCIA_MAX_ROJO;
 Monitor.print(cerca ? "ROJO VALIDADO: left = " : "ROJO RECHAZADO: left = ");
 Monitor.print(izquierdaCm);
 Monitor.println(" cm (se requiere mayor que 0 y menor que 10)");
 return cerca;
}

// Se recibe una clasificacion; confirmar NO significa que ya se entrego un kit.
// -1 indica fallo de captura/cierre de Python: nunca cuenta como escena vacia.
int establecerEstado(int estado) {
 if (estado < -1 || estado > 3) return -2;
 unsigned long ahora = millis();
 bool continuo = recibiendoOrdenes && ahora-ultimaOrden <= MAX_INTERVALO_MENSAJES;
 ultimaOrden = ahora;
 recibiendoOrdenes = true;
 // Durante una entrega no se vuelve a medir ni se cancela un ciclo iniciado.
 bool rojoPermitido = true;
 if (estado == 3 && faseAtencion == 0) rojoPermitido = validarRojoCerca();
 estadoActual = (estado == 3 && !rojoPermitido) ? 0 : estado;
 if (faseAtencion == 0) mostrarDibujo(estadoActual < 0 ? 4 : estadoActual);

 if (estado != 0 || !continuo || faseAtencion != 0) contandoAusencia = false;
 if (faseAtencion == 0 && victimaBloqueada && estado == 0) {
  if (!contandoAusencia) { contandoAusencia=true; inicioAusencia=ahora; }
  else if (ahora-inicioAusencia >= TIEMPO_REARME) {
   victimaBloqueada=false;
   contandoAusencia=false;
   Monitor.println("Listo para otra victima");
  }
 }
 // Usar el estado ORIGINAL para el rearme: rojo lejano no significa ausencia.
 // El ACK conserva el valor recibido para seguir siendo compatible con Python.
 if (faseAtencion == 0 && !victimaBloqueada && estado > 0 && rojoPermitido)
  iniciarAtencion(estado);
 return estado;
}
void revisarComunicacion() {
 if (recibiendoOrdenes && millis()-ultimaOrden >= tiempoSinOrden) {
  recibiendoOrdenes=false;
  estadoActual=-1;
  contandoAusencia=false;
  if (faseAtencion == 0) mostrarDibujo(4);
 }
}
void aplicarMovimiento(Movimiento movimiento) {
 switch (movimiento) {
  case PARADO: detener(); break;
  case ADELANTE: avanzar(velocidad); break;
  case IZQUIERDA: girarIzquierda(velocidad); break;
  case DERECHA: girarDerecha(velocidad); break;
 }
}
void iniciarSecuencia(const Paso* pasos,int cantidad) {
 secuenciaActual=pasos; cantidadPasos=cantidad; pasoActual=0;
 aplicarMovimiento(secuenciaActual[pasoActual].movimiento);
 inicioPaso=millis();
}
bool actualizarSecuencia() {
 if (secuenciaActual==nullptr) return false;
 if (millis()-inicioPaso < secuenciaActual[pasoActual].duracion) return true;
 pasoActual++;
 if (pasoActual >= cantidadPasos) { secuenciaActual=nullptr; return false; }
 aplicarMovimiento(secuenciaActual[pasoActual].movimiento);
 inicioPaso=millis();
 return true;
}
void iniciarAtencion(int estado) {
 victimaBloqueada=true;
 contandoAusencia=false;
 victimaEnAtencion=estado;
 inicioPausa=millis();
 detener();
 mostrarDibujo(estado);
 inicioFase=millis();
 if (estado==1) {
  faseAtencion=1;
  servoMotor.write(ANGULO_REPOSO);
  Monitor.println("ILESO: detenido 3 segundos");
 } else {
  kitsPendientes=estado==3 ? 2 : 1;
  faseAtencion=2;
  servoMotor.write(ANGULO_LIBERAR);
  Monitor.print("Entrega iniciada. Kits: "); Monitor.println(kitsPendientes);
 }
}
void terminarAtencion() {
 servoMotor.write(ANGULO_REPOSO);
 // Descontar la parada del tiempo de giro/avance que estaba en curso.
 if (secuenciaActual!=nullptr) {
  inicioPaso += millis()-inicioPausa;
  aplicarMovimiento(secuenciaActual[pasoActual].movimiento);
 }
 faseAtencion=0;
 victimaEnAtencion=0;
 contandoAusencia=false;
 mostrarDibujo(!recibiendoOrdenes || estadoActual<0 ? 4 : estadoActual);
 Monitor.println("Atencion terminada. Continuando laberinto");
}
bool actualizarAtencion() {
 if (faseAtencion==0) return false;
 unsigned long ahora=millis();
 if (faseAtencion==1 && ahora-inicioFase>=TIEMPO_ILESO) terminarAtencion();
 else if (faseAtencion==2 && ahora-inicioFase>=TIEMPO_LIBERAR) {
  servoMotor.write(ANGULO_REPOSO);
  faseAtencion=3; inicioFase=ahora;
 } else if (faseAtencion==3 && ahora-inicioFase>=TIEMPO_REGRESAR) {
  kitsPendientes--;
  if (kitsPendientes==0) terminarAtencion();
  else {
   servoMotor.write(ANGULO_LIBERAR);
   faseAtencion=2; inicioFase=ahora;
  }
 }
 return true;
}
void setup() {
 pinMode(trig,OUTPUT); pinMode(echo,INPUT); digitalWrite(trig,LOW);
 pinMode(RPWM_IZQ,OUTPUT); pinMode(LPWM_IZQ,OUTPUT);
 pinMode(RPWM_DER,OUTPUT); pinMode(LPWM_DER,OUTPUT);
 analogWriteResolution(8); detener();
 // Cargar 45 grados antes de activar los pulsos. No usar detach(): sostiene kits.
 servoMotor.write(ANGULO_REPOSO);
 servoMotor.attach(PIN_SERVO);
 servoMotor.write(ANGULO_REPOSO);
 matriz.begin(); matriz.setGrayscaleBits(1); mostrarDibujo(4);
 Bridge.begin(); Monitor.begin(115200);
 Bridge.provide_safe("establecer_estado",establecerEstado);
 Wire.begin(); Wire.setClock(100000);
 delay(1000);
 if (sensorIzquierda.begin(0x29,true,&Wire)) {
  vlDisponible=true; Monitor.println("VL53L0X conectado");
 } else Monitor.println("Error al conectar VL53L0X");
 Monitor.println("Laberinto, camara y servo iniciados");
}
void loop() {
 revisarComunicacion();
 // Prioridad a la entrega. No hay delays largos durante la atencion.
 if (actualizarAtencion()) { delay(1); return; }
 if (actualizarSecuencia()) { delay(1); return; }
 digitalWrite(trig,LOW); delayMicroseconds(4);
 digitalWrite(trig,HIGH); delayMicroseconds(10); digitalWrite(trig,LOW);
 long duracion=pulseIn(echo,HIGH,30000);
 float distancia=-1;
 if (duracion>0) { duracion=duracion/2; distancia=duracion/29.0; }
 float distance1=-1;
 if (vlDisponible) {
  VL53L0X_RangingMeasurementData_t medida;
  sensorIzquierda.rangingTest(&medida,false);
  if (medida.RangeStatus==0) distance1=(medida.RangeMilliMeter/10.0)-1.5;
 }
 Monitor.print("ULTRA: "); Monitor.print(distancia); Monitor.println(" cm");
 Monitor.print("left: "); Monitor.print(distance1); Monitor.println(" cm");
 Monitor.println("--------------------");
 // Se conserva tu criterio de navegacion para lecturas izquierdas negativas.
 if (distance1<0) distance1=100;
 if (distancia<0) {
  Monitor.println("Esperando lecturas validas");
  iniciarSecuencia(esperaLectura,sizeof(esperaLectura)/sizeof(esperaLectura[0]));
  delay(1); return;
 }
 if (distance1 < 13) {
  if (distancia < 6) {
   Monitor.println("DECISION: GIRAR A LA DERECHA");
   iniciarSecuencia(maniobraDerecha,sizeof(maniobraDerecha)/sizeof(maniobraDerecha[0]));
  } else {
   Monitor.println("DECISION: AVANZAR");
   avanzar(velocidad);
  }
 } else {
  Monitor.println("DECISION: MANIOBRA IZQUIERDA");
  Monitor.println("Primero avanza 2 segundos; despues gira");
  iniciarSecuencia(maniobraIzquierda,sizeof(maniobraIzquierda)/sizeof(maniobraIzquierda[0]));
 }
 delay(1);
}
